#include "hub.h"
#include "sampler.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#endif

#include "httplib.h"

namespace fs = std::filesystem;

namespace passo {

namespace {
double nowSec() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}
bool validT(int t) { return t >= 0 && t < NT; }
bool validS(int s) { return s >= 0 && s < MAXS; }
std::string readFile(const std::string& utf8path) {
  std::ifstream f(fs::u8path(utf8path), std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
bool writeFile(const std::string& utf8path, const void* d, size_t n) {
  std::ofstream f(fs::u8path(utf8path), std::ios::binary);
  if (!f) return false;
  f.write((const char*)d, (std::streamsize)n);
  return (bool)f;
}
// p is inside base (no "..", no absolute paths out of the library)
bool insideDirPub(const fs::path& base, const fs::path& p) {
  std::error_code ec;
  fs::path b = fs::weakly_canonical(base, ec), q = fs::weakly_canonical(p, ec);
  auto bi = b.begin(), qi = q.begin();
  for (; bi != b.end(); ++bi, ++qi) if (qi == q.end() || *bi != *qi) return false;
  return true;
}
std::string safeName(const std::string& n) {
  std::string o;
  for (unsigned char c : n) {
    if (c >= 0x80 || std::isalnum(c) || c == '-' || c == '_' || c == ' ') o += (char)c;
    if (o.size() >= 60) break;
  }
  while (!o.empty() && o.back() == ' ') o.pop_back();
  return o.empty() ? std::string("campione") : o;
}
}  // namespace

std::string Hub::baseDir() {
  std::string base;
#ifdef _WIN32
  PWSTR w = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &w)) && w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    base = s;
    CoTaskMemFree(w);
  }
#endif
  if (base.empty()) {
    const char* h = std::getenv("PASSO16_HOME");
    if (!h) h = std::getenv("HOME");
    base = std::string(h ? h : ".") + "/Documents";
  }
  std::string dir = base + "/PASSO-16";
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  return dir;
}

std::string Hub::samplesDir() {
  std::string dir = baseDir() + "/samples";
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  return dir;
}

std::string Hub::banksDir() {
  std::string dir = baseDir() + "/banche";
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  return dir;
}

Hub::Hub(Engine& e) : eng_(e) {
  demoModel(M_);
  for (int t = 0; t < NT; t++) {
    name_[t] = "Interno";
    view_[t] = builtinSample(t);
  }
  publish();
}

Hub::~Hub() { stop(); }

// ------------------------------------------------------------------ the shared web server
// One server for every PASSO-16 in the process (Windows shares the DLL between them): the first
// one starts it, the last one stops it. Instance n answers at /n/ and /n/api/...; "/" and /api/...
// are the first one (a single PASSO-16 works as before).
namespace {
struct Router {
  std::mutex lifeMu;                 // start / stop of the server
  std::mutex mu;                     // the list
  std::condition_variable cv;
  struct Entry { Hub* h; int n; int busy; };
  std::vector<Entry> hubs;
  std::unique_ptr<httplib::Server> srv;
  std::thread th;
  int port = 0;

  // a hub for a request: kept alive until give() (stop() waits for it)
  Hub* take(int n) {
    std::lock_guard<std::mutex> lk(mu);
    Entry* best = nullptr;
    for (auto& e : hubs)
      if (n > 0 ? e.n == n : (!best || e.n < best->n)) best = &e;
    if (!best) return nullptr;
    best->busy++;
    return best->h;
  }
  void give(Hub* h) {
    std::lock_guard<std::mutex> lk(mu);
    for (auto& e : hubs) if (e.h == h) e.busy--;
    cv.notify_all();
  }
  std::string listJson() {
    std::lock_guard<std::mutex> lk(mu);
    std::vector<std::pair<int, Hub*>> v;
    for (auto& e : hubs) v.push_back({e.n, e.h});
    std::sort(v.begin(), v.end());
    std::string o = "[";
    for (size_t i = 0; i < v.size(); i++)
      o += std::string(i ? "," : "") + "{\"n\":" + std::to_string(v[i].first) + ",\"track\":" + jsonStr(v[i].second->trackName()) + "}";
    return o + "]";
  }
  int add(Hub* h, int firstPort);
  void remove(Hub* h);
  void serve(int firstPort);
};
Router& router() {
  static Router* r = new Router();   // never destroyed: no thread to join while the DLL unloads
  return *r;
}

struct Lease {
  Hub* h;
  explicit Lease(int n) : h(router().take(n)) {}
  ~Lease() { if (h) router().give(h); }
};
int instOf(const httplib::Request& q) {
  return q.matches.size() > 1 && q.matches[1].matched ? std::atoi(q.matches[1].str().c_str()) : 0;
}
void jsonOut(httplib::Response& r, const std::string& body) {
  r.set_header("Cache-Control", "no-store");
  r.set_content(body, "application/json; charset=utf-8");
}

void Router::serve(int firstPort) {
  srv = std::make_unique<httplib::Server>();
  auto& s = *srv;
  // every route: /api/x (the first PASSO-16) or /<n>/api/x
  auto get = [&s](const char* path, std::function<void(Hub&, const httplib::Request&, httplib::Response&)> f) {
    s.Get(std::string(R"((?:/(\d+))?)") + path, [f](const httplib::Request& q, httplib::Response& r) {
      Lease l(instOf(q));
      if (!l.h) { r.status = 404; jsonOut(r, "{\"ok\":false,\"err\":\"nessun PASSO-16 con questo numero\"}"); return; }
      f(*l.h, q, r);
    });
  };
  auto post = [&s](const char* path, std::function<void(Hub&, const httplib::Request&, httplib::Response&)> f) {
    s.Post(std::string(R"((?:/(\d+))?)") + path, [f](const httplib::Request& q, httplib::Response& r) {
      Lease l(instOf(q));
      if (!l.h) { r.status = 404; jsonOut(r, "{\"ok\":false,\"err\":\"nessun PASSO-16 con questo numero\"}"); return; }
      f(*l.h, q, r);
    });
  };
  auto page = [](const httplib::Request& q, httplib::Response& r) {
    int n = instOf(q);
    if (n > 0) {
      Lease l(n);
      if (!l.h) {
        r.status = 404;
        r.set_content("<!doctype html><meta charset=utf-8><title>PASSO-16</title><body style=\"font:16px sans-serif;"
                      "background:#111;color:#eee;padding:24px\">Nessun PASSO-16 numero " + std::to_string(n) +
                      ". <a style=\"color:#9cf\" href=\"/\">Vai al primo</a></body>", "text/html; charset=utf-8");
        return;
      }
    }
    r.set_header("Cache-Control", "no-store");
    r.set_content(builtinPage(), "text/html; charset=utf-8");
  };
  s.Get(R"(/(\d+)/?)", page);
  s.Get("/", page);
  get("/api/state", [](Hub& h, const httplib::Request& q, httplib::Response& r) { jsonOut(r, h.stateJson(q.has_param("full"))); });
  get("/api/poll", [](Hub& h, const httplib::Request&, httplib::Response& r) { jsonOut(r, h.pollJson()); });
  get("/api/instances", [](Hub&, const httplib::Request&, httplib::Response& r) {
    jsonOut(r, "{\"list\":" + router().listJson() + "}");
  });
  post("/api/cmd", [](Hub& h, const httplib::Request& q, httplib::Response& r) { jsonOut(r, h.command(q.body)); });
  post("/api/sample", [](Hub& h, const httplib::Request& q, httplib::Response& r) {
    int t = q.has_param("t") ? std::atoi(q.get_param_value("t").c_str()) : -1;
    jsonOut(r, h.loadSampleWav(t, q.has_param("name") ? q.get_param_value("name") : "campione", q.body));
  });
  get("/api/wave", [](Hub& h, const httplib::Request& q, httplib::Response& r) {
    int t = q.has_param("t") ? std::atoi(q.get_param_value("t").c_str()) : 0;
    int n = q.has_param("n") ? std::atoi(q.get_param_value("n").c_str()) : 600;
    int a = q.has_param("a") ? std::atoi(q.get_param_value("a").c_str()) : -1;
    int b = q.has_param("b") ? std::atoi(q.get_param_value("b").c_str()) : -1;
    jsonOut(r, h.waveJson(t, n, a, b));
  });
  get("/api/transients", [](Hub& h, const httplib::Request& q, httplib::Response& r) {
    int t = q.has_param("t") ? std::atoi(q.get_param_value("t").c_str()) : 0;
    int sens = q.has_param("sens") ? std::atoi(q.get_param_value("sens").c_str()) : 50;
    jsonOut(r, h.transientsJson(t, sens));
  });
  get("/api/banks", [](Hub& h, const httplib::Request&, httplib::Response& r) { jsonOut(r, h.banksJson()); });
  get("/api/library", [](Hub& h, const httplib::Request&, httplib::Response& r) { jsonOut(r, h.libraryJson()); });
  post("/api/bankfile", [](Hub& h, const httplib::Request& q, httplib::Response& r) {
    jsonOut(r, h.importBankFile(q.has_param("bank") ? q.get_param_value("bank") : "",
                                q.has_param("file") ? q.get_param_value("file") : "", q.body));
  });
  s.set_payload_max_length(200u * 1024 * 1024);
  for (int p = firstPort; p < firstPort + 10; p++) {
    if (s.bind_to_port("0.0.0.0", p)) {
      port = p;
      th = std::thread([this] { srv->listen_after_bind(); });
      srv->wait_until_ready();   // else a stop() right after start() (the validator does it) is lost
      return;
    }
  }
  srv.reset();
  port = 0;
}

int Router::add(Hub* h, int firstPort) {
  std::lock_guard<std::mutex> life(lifeMu);
  int n = 1;
  {
    std::lock_guard<std::mutex> lk(mu);
    for (bool used = true; used; ) {   // the lowest free number
      used = false;
      for (auto& e : hubs) if (e.n == n) { used = true; n++; break; }
    }
    hubs.push_back({h, n, 0});
  }
  if (!srv) serve(firstPort);
  return n;
}

void Router::remove(Hub* h) {
  std::lock_guard<std::mutex> life(lifeMu);
  bool empty;
  {
    std::unique_lock<std::mutex> lk(mu);
    cv.wait(lk, [&] {   // a request still working on it
      for (auto& e : hubs) if (e.h == h) return e.busy <= 0;
      return true;
    });
    hubs.erase(std::remove_if(hubs.begin(), hubs.end(), [&](const Entry& e) { return e.h == h; }), hubs.end());
    empty = hubs.empty();
  }
  if (empty && srv) {
    srv->stop();
    if (th.joinable()) th.join();
    srv.reset();
    port = 0;
  }
}
}  // namespace

int Hub::port() const { return router().port; }

bool Hub::start(int firstPort) {
  if (run_) return true;
  run_ = true;
  pumpThread_ = std::thread([this] { pump(); });
  inst_ = router().add(this, firstPort);
  Launchpad::get().acquire();
  return port() > 0;
}

void Hub::stop() {
  if (!run_) return;
  router().remove(this);   // no request on it after this
  Launchpad::get().release();
  run_ = false;
  if (pumpThread_.joinable()) pumpThread_.join();
  for (int t = 0; t < NT; t++) if (ledState_ >> t & 1) leds_.note(ledCh_, 36 + t, false);   // pads dark
  ledState_ = 0;
  leds_.close();
}

void Hub::publish() {
  version_++;
  eng_.models.back() = M_;
  eng_.models.publish();
  std::lock_guard<std::mutex> lk(namesMu_);
  patNames_.resize((size_t)M_.npat);
  for (int p = 0; p < M_.npat; p++) patNames_[(size_t)p] = patternLabel(p, M_.pat[p].name);
}

std::vector<std::string> Hub::patternNames(int inst) {
  Lease l(inst);
  if (!l.h) return {};
  std::lock_guard<std::mutex> lk(l.h->namesMu_);
  return l.h->patNames_;
}

// ------------------------------------------------------------------ for the Launchpad
std::vector<int> Hub::instances() {
  std::lock_guard<std::mutex> lk(router().mu);
  std::vector<int> v;
  for (auto& e : router().hubs) v.push_back(e.n);
  std::sort(v.begin(), v.end());
  return v;
}

bool Hub::padView(int n, PadView& v) {
  if (n <= 0) return false;
  Lease l(n);
  if (!l.h) return false;
  Hub& h = *l.h;
  Engine& e = h.eng_;
  v.queued = e.queuedPattern.load();
  v.pat = e.curPattern.load();
  v.step = e.rolling.load() && e.processing() ? e.playStep.load() : -1;
  v.mute = h.instMute_;
  v.solo = h.instSolo_;
  v.silent = e.silent;
  v.locked = h.patLock_;
  v.bank = h.bankIdx_;
  v.nbanks = (int)bankNames().size();
  std::lock_guard<std::mutex> lk(h.mu_);
  v.bankNext = h.pendingKit_ || h.bankBusy_ || h.bankReqSeq_.load() != h.bankDone_.load() ? h.bankReq_.load() : -1;
  if (v.version == h.version_ && v.cachedPat == v.pat) return true;
  const Model& m = h.M_;
  v.version = h.version_;
  v.npat = m.npat;
  v.pat = std::max(0, std::min(m.npat - 1, v.pat));
  v.cachedPat = v.pat;
  v.len = m.pat[v.pat].len;
  v.audible = 0;
  const bool solo = anySolo(m);
  for (int t = 0; t < NT; t++) {
    if (audible(m, t, solo)) v.audible |= 1u << t;
    v.on[t] = 0;
    for (int s = 0; s < MAXS; s++) if (m.pat[v.pat].tr[t][s].on) v.on[t] |= 1ull << s;
  }
  for (int p = 0; p < NPAT; p++) {
    v.filled[p] = false;
    if (p < m.npat)
      for (int t = 0; t < NT && !v.filled[p]; t++)
        for (int s = 0; s < m.pat[p].len; s++) if (m.pat[p].tr[t][s].on) { v.filled[p] = true; break; }
  }
  return true;
}

void Hub::padCommand(int n, const std::string& json) { Lease l(n); if (l.h) l.h->command(json); }
void Hub::padBank(int n, int index) { Lease l(n); if (l.h) l.h->requestBank(index); }

void Hub::padMute(int n) {
  Lease l(n);
  if (!l.h) return;
  if (l.h->instSolo_) l.h->instSolo_ = false;
  else l.h->instMute_ = !l.h->instMute_;
  updateSilent();
}

void Hub::padSolo(int n) {
  for (int i : instances()) {
    Lease l(i);
    if (!l.h) continue;
    if (i != n) { l.h->instSolo_ = false; continue; }
    l.h->instSolo_ = !l.h->instSolo_;
    if (l.h->instSolo_) l.h->instMute_ = false;
  }
  updateSilent();
}

void Hub::updateSilent() {
  std::lock_guard<std::mutex> lk(router().mu);
  bool solo = false;
  for (auto& e : router().hubs) solo = solo || e.h->instSolo_;
  for (auto& e : router().hubs) e.h->eng_.silent = e.h->instMute_ || (solo && !e.h->instSolo_);
}

void Hub::takeSnapshot(const Model& m, Snapshot& s) {
  s.head = m;
  s.pats.resize((size_t)m.npat);
  for (int p = 0; p < m.npat; p++) {
    auto& d = s.pats[(size_t)p];
    d.len = m.pat[p].len;
    std::memcpy(d.name, m.pat[p].name, sizeof d.name);
    d.tr.clear();
    for (int t = 0; t < NT; t++)
      for (int k = 0; k < MAXS; k++)
        if (m.pat[p].tr[t][k].on) d.tr.push_back({(uint16_t)(t * MAXS + k), m.pat[p].tr[t][k]});
  }
}

void Hub::putSnapshot(const Snapshot& s, Model& m) {
  static_cast<ModelHead&>(m) = s.head;
  for (int p = 0; p < m.npat; p++) {
    const auto& d = s.pats[(size_t)p];
    m.pat[p] = Pattern();
    m.pat[p].len = d.len;
    std::memcpy(m.pat[p].name, d.name, sizeof d.name);
    for (auto& g : d.tr) m.pat[p].tr[g.first / MAXS][g.first % MAXS] = g.second;
  }
}

void Hub::patternsChanged() {
  if (M_.reqPattern >= M_.npat) M_.reqPattern = M_.npat - 1;
  if (!eng_.processing()) {   // the engine does it by itself when it runs
    if (eng_.curPattern.load() >= M_.npat) eng_.curPattern.store(M_.npat - 1);
    if (eng_.queuedPattern.load() >= M_.npat) eng_.queuedPattern.store(-1);
  }
}

// one undo step per gesture: the same command on the same target within a second is one step
void Hub::pushUndo(const std::string& key, int t, int s) {
  std::string k = key + ":" + std::to_string(t) + ":" + std::to_string(s);
  double now = nowSec();
  if (k == undoKey_ && now - undoAt_ < 1.0) { undoAt_ = now; return; }
  undoKey_ = k;
  undoAt_ = now;
  undo_.push_back(std::make_unique<Snapshot>());
  takeSnapshot(M_, *undo_.back());
  if (undo_.size() > 60) undo_.pop_front();
}

void Hub::setSample(int t, Sample* s, const std::string& name, const std::string& path) {
  Cmd c{Cmd::SAMPLE};
  c.t = t;
  c.sample = s;
  if (!eng_.cmds.push(c)) { delete s; return; }
  view_[t] = s ? s : builtinSample(t);
  name_[t] = s ? name : "Interno";
  path_[t] = s ? path : "";
  sid_[t]++;
  version_++;
}

void Hub::pump() {
  while (run_) {
    pumpBank();
    Event e;
    bool changed = false;
    while (eng_.events.pop(e)) {
      std::lock_guard<std::mutex> lk(mu_);
      switch (e.type) {
        case Event::KIT_GO:
          if (pendingKit_) {
            applyKit(*pendingKit_);
            pendingKit_.reset();
            changed = true;
          }
          break;
        case Event::REC_TRIG:
          if (!patLock_ && validP(e.pat) && validT(e.t) && validS(e.s) && !trig(e.pat, e.t, e.s).on) {
            pushUndo("rec", -1, -1);
            Trig& g = trig(e.pat, e.t, e.s);
            g = Trig();
            g.on = 1;
            changed = true;
          }
          break;
        case Event::CC_PARAM:
          if (validT(e.t) && e.k >= 0 && e.k < NP && !(patLock_ && validS(e.s))) {
            pushUndo("cc", e.t, e.k);
            int v = clampParam(e.k, e.v);
            if (validS(e.s) && validP(e.pat)) {
              Trig& g = trig(e.pat, e.t, e.s);
              if (!g.on) { g = Trig(); g.on = 1; }
              g.lock[e.k] = (int8_t)v;
              g.lockMask |= (1u << e.k);
            } else {
              M_.trk[e.t].p[e.k] = (int16_t)v;
            }
            changed = true;
          }
          break;
        case Event::PAD_SELECT:   // pad of the selected track again: back to the whole track
          if (validT(e.t)) {
            if (M_.selT == e.t) M_.selS = -1;
            else { M_.selT = e.t; M_.selS = -1; }
            changed = true;
          }
          break;
        case Event::PAD_FOLLOW:
          if (validT(e.t) && M_.selT != e.t) { M_.selT = e.t; M_.selS = -1; changed = true; }
          break;
        case Event::PAD_MUTE:
          if (validT(e.t)) { M_.trk[e.t].mute ^= 1; changed = true; }
          break;
        case Event::PAD_SOLO:
          if (validT(e.t)) { M_.trk[e.t].solo ^= 1; changed = true; }
          break;
        case Event::FREE_SAMPLE: delete e.sample; break;
        case Event::REC_DONE: {
          int frames = e.v;
          if (frames > 1000) {
            auto* s = new Sample();
            s->sr = e.t > 0 ? e.t : sr_;
            s->L.assign(e.recL, e.recL + frames);
            s->R.assign(e.recR, e.recR + frames);
            if (!recThr_) trimLeadingSilence(*s);
            int t = validT(recT_) ? recT_ : M_.selT;
            std::string name = "Campionato " + std::to_string(++recCount_);
            replaceSample(t, s, name, name);
          }
          delete[] e.recL;
          delete[] e.recR;
          break;
        }
      }
    }
    if (changed) {
      std::lock_guard<std::mutex> lk(mu_);
      publish();
    }
    updateLeds();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

// BeatStep pads: play mode = flash with the track's hits (you see what is playing),
// select = the selected track, mute = the muted tracks, solo = the soloed ones
namespace {
std::atomic<int> gBsLights{-1};      // -1 = not read yet
std::string bsLightsFile() { return Hub::baseDir() + "/luci-beatstep.txt"; }
}  // namespace

bool Hub::beatstepLights() {
  int v = gBsLights.load();
  if (v < 0) {
    v = readFile(bsLightsFile()).rfind("1", 0) == 0 ? 1 : 0;
    gBsLights = v;
  }
  return v == 1;
}

void Hub::setBeatstepLights(bool on) {
  gBsLights = on ? 1 : 0;
  writeFile(bsLightsFile(), on ? "1\n" : "0\n", 2);
}

void Hub::updateLeds() {
  double now = nowSec();
  if (!beatstepLights()) {
    eng_.ledHits.exchange(0);
    std::lock_guard<std::mutex> lk(mu_);
    if (leds_.isOpen()) {
      for (int t = 0; t < NT; t++) if (ledState_ >> t & 1) leds_.note(ledCh_, 36 + t, false);
      leds_.close();
    }
    ledState_ = 0;
    ledRetry_ = 0;
    ledStatus_ = "luci del BeatStep spente";
    return;
  }
  if (!leds_.isOpen()) {
    if (now >= ledRetry_) {
      ledRetry_ = now + 3;
      leds_.open();
      ledState_ = 0;
      std::lock_guard<std::mutex> lk(mu_);
      ledStatus_ = leds_.status();
    }
    eng_.ledHits.exchange(0);
    return;
  }
  const int mode = eng_.padMode.load();
  uint32_t hitBits = eng_.ledHits.exchange(0), want = 0;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (int t = 0; t < NT; t++) {
      bool on = false;
      if (mode == 0) { if (hitBits >> t & 1) ledUntil_[t] = now + 0.07; on = now < ledUntil_[t]; }
      else if (mode == 1) on = M_.selT == t;
      else if (mode == 2) on = M_.trk[t].mute != 0;
      else on = M_.trk[t].solo != 0;
      if (on) want |= 1u << t;
    }
  }
  if (mode != ledCh_) {   // switched with CHAN + pad: clear the old channel's lights
    for (int t = 0; t < NT; t++) if (ledState_ >> t & 1) leds_.note(ledCh_, 36 + t, false);
    ledState_ = 0;
    ledCh_ = mode;
  }
  for (int t = 0; t < NT; t++) {
    bool w = want >> t & 1, h = ledState_ >> t & 1;
    if (w != h) { std::lock_guard<std::mutex> lk(mu_); leds_.note(mode, 36 + t, w); }
  }
  ledState_ = want;
  if (!leds_.isOpen()) {
    std::lock_guard<std::mutex> lk(mu_);
    ledStatus_ = leds_.status();
  }
}

void Hub::writeModel(std::string& o, bool forHost, bool allSteps) {
  char b[64];
  auto num = [&](const char* k, double v) { std::snprintf(b, sizeof b, "\"%s\":%g,", k, v); o += b; };
  num("swing", M_.swing);
  num("vol", M_.vol);
  num("selT", M_.selT);
  num("selS", M_.selS);
  num("fill", M_.fill);
  num("recLive", M_.recLive);
  num("iplay", M_.internalPlay);
  num("padSel", M_.padSelect);
  o += "\"bank\":" + jsonStr(bank_) + ",";
  if (!bankErr_.empty()) o += "\"bankErr\":" + jsonStr(bankErr_) + ",";
  if (pendingKit_) o += "\"bankNext\":" + jsonStr(pendingKit_->bank) + ",";
  o += "\"tracks\":[";
  for (int t = 0; t < NT; t++) {
    const Track& k = M_.trk[t];
    if (t) o += ',';
    o += "{\"name\":" + jsonStr(std::string(k.name, strnlen(k.name, sizeof k.name)));
    std::snprintf(b, sizeof b, ",\"mute\":%d,\"solo\":%d,\"ch\":%d,\"note\":%d,\"p\":[", k.mute, k.solo, k.midiCh, k.midiNote);
    o += b;
    for (int p = 0; p < NP; p++) { if (p) o += ','; o += std::to_string(k.p[p]); }
    o += "],\"choke\":" + std::to_string(k.choke) + ",\"rrMode\":" + std::to_string(k.rrMode) + ",\"rr\":[";
    bool f1 = true;
    for (int i = 0; i < NRR; i++) {
      if (rrName_[t][i].empty()) continue;
      o += std::string(f1 ? "" : ",") + "{\"i\":" + std::to_string(i) + ",\"name\":" + jsonStr(rrName_[t][i]);
      if (forHost) o += ",\"path\":" + jsonStr(rrPath_[t][i]);
      o += "}";
      f1 = false;
    }
    o += "],\"sample\":" + jsonStr(name_[t]);
    if (forHost) o += ",\"path\":" + jsonStr(path_[t]);
    else {
      std::snprintf(b, sizeof b, ",\"frames\":%d,\"sr\":%g,\"sid\":%u,\"sundo\":%d", view_[t]->frames(), view_[t]->sr,
                    sid_[t], (int)sampUndo_[t].size());
      o += b;
    }
    o += '}';
  }
  o += "],\"pats\":[";
  // the page only draws one pattern: the steps of the others stay here (they can be many), with
  // just how many they are; it asks again when the pattern changes
  const int now = eng_.curPattern.load(), next = eng_.queuedPattern.load();
  for (int p = 0; p < M_.npat; p++) {
    if (p) o += ',';
    o += "{\"len\":" + std::to_string(M_.pat[p].len);
    if (M_.pat[p].name[0]) o += ",\"name\":" + jsonStr(M_.pat[p].name);
    if (!allSteps && p != now && p != next && p != M_.reqPattern) {
      int n = 0;
      for (auto& row : M_.pat[p].tr) for (auto& g : row) n += g.on ? 1 : 0;
      o += ",\"n\":" + std::to_string(n) + "}";
      continue;
    }
    o += ",\"trigs\":[";
    bool first = true;
    for (int t = 0; t < NT; t++)
      for (int s = 0; s < MAXS; s++) {
        const Trig& g = M_.pat[p].tr[t][s];
        if (!g.on) continue;
        if (!first) o += ',';
        first = false;
        std::snprintf(b, sizeof b, "[%d,%d,%d,%d,[", t, s, g.prob, g.cond);
        o += b;
        bool f2 = true;
        for (int k = 0; k < NP; k++)
          if (g.locked(k)) {
            std::snprintf(b, sizeof b, "%s[%d,%d]", f2 ? "" : ",", k, g.lock[k]);
            o += b;
            f2 = false;
          }
        o += "]]";
      }
    o += "]}";
  }
  o += ']';
}

bool Hub::readModel(const J& j, Model& m, std::string* names, std::string* paths) {
  if (j.t != J::OBJ || j["tracks"].t != J::ARR || j["pats"].t != J::ARR) return false;
  defaultModel(m);
  m.swing = std::max(50, std::min(75, j["swing"].i(54)));
  m.vol = std::max(0, std::min(100, j["vol"].i(80)));
  m.fill = 0;
  m.recLive = 0;
  m.internalPlay = 0;
  m.padSelect = (uint8_t)j["padSel"].i(1);
  m.selT = std::max(0, std::min(NT - 1, j["selT"].i(0)));
  m.selS = -1;
  for (int t = 0; t < NT && t < (int)j["tracks"].size(); t++) {
    const J& k = j["tracks"][t];
    Track& tk = m.trk[t];
    std::string nm = k["name"].str(tk.name);
    std::memset(tk.name, 0, sizeof tk.name);
    std::strncpy(tk.name, nm.c_str(), sizeof tk.name - 1);
    tk.mute = (uint8_t)k["mute"].i();
    tk.solo = (uint8_t)k["solo"].i();
    tk.midiCh = (uint8_t)std::max(0, std::min(16, k["ch"].i()));
    tk.midiNote = (uint8_t)std::max(0, std::min(127, k["note"].i(60)));
    tk.choke = (uint8_t)std::max(0, std::min(4, k["choke"].i(0)));
    tk.rrMode = (uint8_t)std::max(0, std::min(2, k["rrMode"].i(0)));
    for (int p = 0; p < NP && p < (int)k["p"].size(); p++) tk.p[p] = (int16_t)clampParam(p, k["p"][p].i(kParams[p].def));
    if (names) names[t] = k["sample"].str("Interno");
    if (paths) paths[t] = k["path"].str("");
  }
  m.npat = std::max(NPAT0, std::min(NPAT, (int)j["pats"].size()));
  for (int p = 0; p < m.npat && p < (int)j["pats"].size(); p++) {
    const J& P = j["pats"][p];
    int len = P["len"].i(16);
    copyName(m.pat[p].name, sizeof m.pat[p].name, P["name"].str());
    m.pat[p].len = len == 32 || len == 48 || len == 64 ? len : 16;
    for (size_t i = 0; i < P["trigs"].size(); i++) {
      const J& g = P["trigs"][i];
      int t = g[(size_t)0].i(-1), s = g[1].i(-1);
      if (!validT(t) || !validS(s)) continue;
      Trig& tg = m.pat[p].tr[t][s];
      tg = Trig();
      tg.on = 1;
      tg.prob = (uint8_t)std::max(0, std::min(100, g[2].i(100)));
      tg.cond = (uint8_t)std::max(0, std::min(kNumConds - 1, g[3].i(0)));
      for (size_t l = 0; l < g[4].size(); l++) {
        int k = g[4][l][(size_t)0].i(-1);
        if (k < 0 || k >= NP) continue;
        tg.lock[k] = (int8_t)clampParam(k, g[4][l][1].i());
        tg.lockMask |= (1u << k);
      }
    }
  }
  return true;
}

std::string Hub::modelJson() {
  std::string o = "{\"passo16\":1,\"bank\":" + jsonStr(bank_) + ",";
  writeModel(o, true, true);
  return o + "}";
}

// the folder in use is the project itself (an older PASSO-16 opens it as before); the others follow
std::string Hub::saveState() {
  std::lock_guard<std::mutex> lk(mu_);
  std::string o = modelJson();
  o.pop_back();
  o += ",\"folders\":[";
  for (size_t i = 0; i < folders_.size(); i++) {
    const Folder& f = folders_[i];
    o += std::string(i ? "," : "") + "{\"name\":" + jsonStr(f.name) + ",\"lock\":" + (f.lock ? "1" : "0");
    if ((int)i == curF_) o += ",\"cur\":1}";
    else o += ",\"pat\":" + std::to_string(f.pat) + ",\"data\":" + jsonStr(f.data) + "}";
  }
  return o + "]}";
}

void Hub::setRR(int t, int idx, Sample* s, const std::string& name, const std::string& path) {
  Cmd c{Cmd::RR};
  c.t = t;
  c.idx = idx;
  c.sample = s;
  if (!eng_.cmds.push(c)) { delete s; return; }
  rrName_[t][idx] = s ? name : "";
  rrPath_[t][idx] = s ? path : "";
  version_++;
}

void Hub::clearRR(int t) {
  for (int i = 0; i < NRR; i++) if (!rrName_[t][i].empty()) setRR(t, i, nullptr, "", "");
}

Hub::Loaded::~Loaded() {
  for (auto* x : smp) delete x;
  for (auto& r : rr) for (auto* x : r) delete x;
}

// the samples are read outside the lock (files can be big)
bool Hub::readState(const J& j, Loaded& l) {
  l.m = std::make_unique<Model>();
  if (!readModel(j, *l.m, l.names, l.paths)) return false;
  l.bank = j["bank"].str("Interna");
  for (int t = 0; t < NT; t++) {
    if (!l.paths[t].empty()) {
      std::string d = readFile(l.paths[t]);
      if (!d.empty()) l.smp[t] = parseWav((const uint8_t*)d.data(), d.size());
    }
    const J& rr = j["tracks"][(size_t)t]["rr"];
    for (size_t i = 0; i < rr.size() && i < (size_t)NRR; i++) {
      l.rrNames[t][i] = rr[i]["name"].str();
      l.rrPaths[t][i] = rr[i]["path"].str();
      std::string d = l.rrPaths[t][i].empty() ? std::string() : readFile(l.rrPaths[t][i]);
      if (!d.empty()) l.rr[t][i] = parseWav((const uint8_t*)d.data(), d.size());
    }
  }
  return true;
}

void Hub::applyState(Loaded& l) {
  M_ = *l.m;
  for (int t = 0; t < NT; t++) {
    if (l.smp[t]) { setSample(t, l.smp[t], l.names[t], l.paths[t]); l.smp[t] = nullptr; }
    else if (path_[t].size() || view_[t] != builtinSample(t)) setSample(t, nullptr, "", "");
    clearRR(t);
    for (int i = 0; i < NRR; i++)
      if (l.rr[t][i]) { setRR(t, i, l.rr[t][i], l.rrNames[t][i], l.rrPaths[t][i]); l.rr[t][i] = nullptr; }
  }
  undo_.clear();
  pendingKit_.reset();
  setBankName(l.bank);
}

bool Hub::loadState(const std::string& json) {
  J j;
  if (!parseJson(json, j)) return false;
  Loaded l;
  if (!readState(j, l)) return false;
  std::lock_guard<std::mutex> lk(mu_);
  applyState(l);
  M_.reqSeq = eng_.models.front().reqSeq + 1;   // ask for pattern 1 again
  M_.reqPattern = 0;
  // the folders (a project from before has none: one, with what is in it)
  folders_.clear();
  curF_ = -1;
  const J& F = j["folders"];
  for (size_t i = 0; i < F.size(); i++) {
    Folder f;
    f.name = F[i]["name"].str();
    f.lock = F[i]["lock"].i(0) != 0;
    f.pat = F[i]["pat"].i(0);
    f.data = F[i]["data"].str();
    const bool cur = F[i]["cur"].i(0) != 0;
    if (f.name.empty() || folderIndex(f.name) >= 0 || (cur ? curF_ >= 0 : f.data.empty())) continue;
    if (cur) curF_ = (int)folders_.size();
    folders_.push_back(std::move(f));
  }
  if (curF_ < 0) {
    std::string n = "Principale";
    while (folderIndex(n) >= 0) n += " 2";
    curF_ = (int)folders_.size();
    folders_.push_back(Folder{n});
  }
  patLock_ = folders_[(size_t)curF_].lock;
  patternsChanged();
  publish();
  return true;
}

// ------------------------------------------------------------------ folders of patterns
std::string Hub::folder() { std::lock_guard<std::mutex> lk(mu_); return folders_[(size_t)curF_].name; }

int Hub::folderIndex(const std::string& name) const {
  for (size_t i = 0; i < folders_.size(); i++) if (folders_[i].name == name) return (int)i;
  return -1;
}

std::string Hub::folderGo(const std::string& name, bool copy) {
  std::string data;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (folders_[(size_t)curF_].name == name) return "";
    int i = folderIndex(name);
    if (i >= 0) data = folders_[(size_t)i].data;
  }
  Loaded l;
  if (!data.empty()) {
    J j;
    if (!parseJson(data, j) || !readState(j, l)) return "la cartella " + name + " non si legge";
  }
  std::lock_guard<std::mutex> lk(mu_);
  const int was = eng_.curPattern.load();
  folders_[(size_t)curF_].data = modelJson();   // put away as it is now
  folders_[(size_t)curF_].pat = was;
  int i = folderIndex(name);
  if (i < 0) { i = (int)folders_.size(); folders_.push_back(Folder{name}); }
  Folder& f = folders_[(size_t)i];
  const uint32_t seq = M_.reqSeq;
  if (l.m) {
    const uint8_t playing = M_.internalPlay;
    applyState(l);
    M_.internalPlay = playing;
    M_.reqPattern = f.pat;
  } else {                                 // a new one: the same sounds, empty patterns (or a copy)
    if (!copy) {
      M_.npat = NPAT0;
      for (int p = 0; p < NPAT0; p++) M_.pat[p] = Pattern();
      M_.reqPattern = 0;
    } else M_.reqPattern = was;
    M_.selS = -1;
    undo_.clear();
    pendingKit_.reset();
  }
  f.data.clear();
  curF_ = i;
  patLock_ = f.lock;
  M_.reqPattern = std::max(0, std::min(M_.npat - 1, M_.reqPattern));
  M_.reqSeq = seq + 1;
  M_.reqNow = 1;
  if (!eng_.processing()) { eng_.curPattern.store(M_.reqPattern); eng_.queuedPattern.store(-1); }
  patternsChanged();
  publish();
  return "";
}

std::string Hub::folderCommand(Hub& from, const std::string& c, const J& j) {
  static std::mutex one;                   // one at a time, over all of them
  std::lock_guard<std::mutex> lk1(one);
  auto bad = [](const std::string& why) { return "{\"ok\":false,\"err\":" + jsonStr(why) + "}"; };
  std::string cur, name = j["name"].str();
  bool there;
  size_t count;
  {
    char b[32];
    copyName(b, sizeof b, name);
    name = b;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    std::lock_guard<std::mutex> lk(from.mu_);
    cur = from.folders_[(size_t)from.curF_].name;
    there = from.folderIndex(name) >= 0;
    count = from.folders_.size();
  }
  std::vector<int> all = instances();
  if (from.inst_ <= 0) return bad("PASSO-16 non attivo");
  std::string err;
  auto each = [&](const std::function<std::string(Hub&)>& f) {
    for (int n : all) {
      Lease l(n);
      if (!l.h) continue;
      std::string e = f(*l.h);
      if (!e.empty()) err = e;
    }
  };
  if (c == "folder" || c == "folderNew") {
    if (name.empty()) return bad("scrivi un nome");
    if (c == "folder" && !there) return bad("questa cartella non c'\xC3\xA8 pi\xC3\xB9");
    if (c == "folderNew" && there) return bad("c'\xC3\xA8 gi\xC3\xA0 una cartella con questo nome");
    if (c == "folderNew" && count >= 32) return bad("massimo 32 cartelle");
    const bool copy = j["copy"].i(0) != 0;
    each([&](Hub& h) { return h.folderGo(name, copy); });
  } else if (c == "folderName") {
    if (name.empty()) return bad("scrivi un nome");
    if (name != cur && there) return bad("c'\xC3\xA8 gi\xC3\xA0 una cartella con questo nome");
    each([&](Hub& h) {
      std::lock_guard<std::mutex> lk(h.mu_);
      int i = h.folderIndex(cur);
      if (i >= 0 && h.folderIndex(name) < 0) { h.folders_[(size_t)i].name = name; h.version_++; }
      return std::string();
    });
  } else if (c == "folderLock") {          // the one in use
    const bool v = j["v"].i(0) != 0;
    each([&](Hub& h) {
      std::lock_guard<std::mutex> lk(h.mu_);
      int i = h.folderIndex(cur);
      if (i >= 0) {
        h.folders_[(size_t)i].lock = v;
        h.patLock_ = h.folders_[(size_t)h.curF_].lock;
        if (v && h.patLock_) { h.M_.recLive = 0; h.M_.selS = -1; }
        h.publish();
      }
      return std::string();
    });
  } else if (c == "folderDel") {           // the one in use: then the first of the others
    if (count < 2) return bad("\xC3\xA8 l'unica cartella");
    if (from.patLock_) return bad("la cartella \xC3\xA8 bloccata: prima sbloccala");
    std::string to;
    {
      std::lock_guard<std::mutex> lk(from.mu_);
      to = from.folders_[from.curF_ == 0 ? 1 : 0].name;
    }
    each([&](Hub& h) {
      std::string e = h.folder() == cur ? h.folderGo(to, false) : std::string();
      if (!e.empty()) return e;
      std::lock_guard<std::mutex> lk(h.mu_);
      int i = h.folderIndex(cur);
      if (i >= 0 && i != h.curF_) {
        h.folders_.erase(h.folders_.begin() + i);
        if (h.curF_ > i) h.curF_--;
        h.version_++;
      }
      return e;
    });
  } else return bad("comando sconosciuto");
  if (!err.empty()) return bad(err);
  std::lock_guard<std::mutex> lk(from.mu_);
  return "{\"ok\":true,\"v\":" + std::to_string(from.version_) + "}";
}

std::string Hub::stateJson(bool full) {
  std::lock_guard<std::mutex> lk(mu_);
  std::string o = "{\"v\":" + std::to_string(version_) + ",\"port\":" + std::to_string(port()) +
                  ",\"inst\":" + std::to_string(inst_) + ",\"track\":" + jsonStr(track_) +
                  ",\"build\":\"" __DATE__ " " __TIME__ "\",";   // which build is running (shown in the page)
  o += "\"folder\":" + std::to_string(curF_) + ",\"locked\":" + (patLock_ ? "1" : "0") + ",\"folders\":[";
  for (size_t i = 0; i < folders_.size(); i++)
    o += std::string(i ? "," : "") + "{\"name\":" + jsonStr(folders_[i].name) + ",\"lock\":" + (folders_[i].lock ? "1" : "0") + "}";
  o += "],";
  writeModel(o, false, full);
  o += ",\"params\":[";
  for (int k = 0; k < NP; k++) {
    char b[160];
    std::snprintf(b, sizeof b, "%s{\"k\":\"%s\",\"n\":%s,\"min\":%d,\"max\":%d,\"def\":%d}", k ? "," : "", kParams[k].key,
                  jsonStr(kParams[k].name).c_str(), kParams[k].min, kParams[k].max, kParams[k].def);
    o += b;
  }
  o += "],\"conds\":[";
  for (int c = 0; c < kNumConds; c++) { if (c) o += ','; o += jsonStr(kCondNames[c]); }
  o += "],\"undo\":" + std::to_string(undo_.size()) + ",\"clip\":" + (clip_ ? "1" : "0") + "}";
  return o;
}

std::string Hub::pollJson() {
  uint32_t v;
  std::string led;
  { std::lock_guard<std::mutex> lk(mu_); v = version_; led = ledStatus_; }
  char b[256];
  std::snprintf(b, sizeof b, "\"recArm\":%d,\"recSec\":%.2f,\"inPk\":%.4f,\"outPk\":%.4f,", (int)eng_.recArmed.load(),
                eng_.recFrames.load() / (sr_ > 0 ? sr_ : 48000), eng_.inPeak.exchange(0), eng_.outPeak.exchange(0));
  std::string o = b;
  std::snprintf(b, sizeof b,
                "{\"v\":%u,\"roll\":%d,\"host\":%d,\"step\":%d,\"pat\":%d,\"q\":%d,\"hits\":%u,\"tempo\":%.2f,\"rec\":%d,\"mode\":%d,\"live\":%d,", v,
                (int)eng_.rolling.load(), (int)eng_.hostPlaying.load(), eng_.playStep.load(), eng_.curPattern.load(),
                eng_.queuedPattern.load(), eng_.hits.exchange(0), eng_.tempo.load(), (int)eng_.recording.load(),
                eng_.padMode.load(), (int)eng_.processing());
  o += std::string("\"bl\":") + (beatstepLights() ? "1" : "0") + ",";
  o += std::string("\"im\":") + (instMute_ ? "1" : "0") + ",\"is\":" + (instSolo_ ? "1" : "0") + ",\"sil\":" +
       (eng_.silent ? "1" : "0") + ",\"lp\":" + jsonStr(Launchpad::get().status()) + ",";
  return std::string(b) + o + "\"led\":" + jsonStr(led) + "}";
}

std::string Hub::waveJson(int t, int points, int ra, int rb) {
  if (!validT(t)) return "{\"ok\":false}";
  points = std::max(50, std::min(4000, points));
  std::lock_guard<std::mutex> lk(mu_);
  const Sample* s = view_[t];
  int n = s->frames();
  if (ra < 0 || rb <= ra) { ra = 0; rb = n; }
  ra = std::max(0, std::min(n, ra));
  rb = std::max(ra + 1, std::min(n, rb));
  const int64_t span = rb - ra;
  std::string o = "{\"ok\":true,\"frames\":" + std::to_string(n) + ",\"sr\":" + std::to_string((int)s->sr) +
                  ",\"a\":" + std::to_string(ra) + ",\"b\":" + std::to_string(rb) + ",\"sid\":" + std::to_string(sid_[t]) + ",\"peaks\":[";
  char b[32];
  for (int x = 0; x < points; x++) {
    int a = ra + (int)((int64_t)x * span / points), e = ra + (int)((int64_t)(x + 1) * span / points);
    if (e <= a) e = a + 1;
    float mn = 0, mx = 0;
    int stepI = std::max(1, (e - a) / 64);
    for (int i = a; i < e && i < n; i += stepI) {
      float v = s->stereo() ? 0.5f * (s->L[i] + s->R[i]) : s->L[i];
      mn = std::min(mn, v);
      mx = std::max(mx, v);
    }
    std::snprintf(b, sizeof b, "%s%.3f,%.3f", x ? "," : "", mn, mx);
    o += b;
  }
  return o + "]}";
}

std::string Hub::loadSampleWav(int t, const std::string& name, const std::string& wav) {
  if (!validT(t)) return "{\"ok\":false,\"err\":\"traccia\"}";
  std::string err;
  Sample* s = parseWav((const uint8_t*)wav.data(), wav.size(), &err);
  if (!s) return "{\"ok\":false,\"err\":" + jsonStr(err) + "}";
  std::string nm = safeName(name);
  std::string path = samplesDir() + "/" + nm + " " + std::to_string((long long)std::time(nullptr)) + ".wav";
  if (!writeFile(path, wav.data(), wav.size())) path.clear();
  std::lock_guard<std::mutex> lk(mu_);
  setSample(t, s, nm, path);
  return "{\"ok\":true,\"saved\":" + std::string(path.empty() ? "false" : "true") + "}";
}

std::string Hub::command(const std::string& body) {
  J j;
  if (!parseJson(body, j) || j.t != J::OBJ) return "{\"ok\":false,\"err\":\"json\"}";
  const std::string c = j["c"].str();
  if (c.rfind("folder", 0) == 0) return folderCommand(*this, c, j);
  const int p = j["p"].i(0), t = j["t"].i(-1), s = j["s"].i(-1), k = j["k"].i(-1), v = j["v"].i(0);
  std::lock_guard<std::mutex> lk(mu_);
  bool pub = true;
  auto ok = [&]() { if (pub) publish(); return "{\"ok\":true,\"v\":" + std::to_string(version_) + "}"; };
  auto bad = [](const char* why) { return std::string("{\"ok\":false,\"err\":\"") + why + "\"}"; };
  const bool pts = validP(p) && validT(t) && validS(s);
  if (patLock_)
    for (const char* x : {"toggle", "clear", "lock", "unlock", "unlockAll", "prob", "cond", "len", "paste", "patNew", "patName",
                          "patDel", "clearPat", "undo", "demo", "euclid", "import"})
      if (c == x) return bad("cartella bloccata: i pattern non si possono cambiare");
  if (patLock_ && c == "rec" && v) return bad("cartella bloccata: i pattern non si possono cambiare");

  if (c == "toggle" && pts) {
    pushUndo(c, t, s);
    Trig& g = trig(p, t, s);
    if (g.on) g = Trig(); else { g = Trig(); g.on = 1; }
    return ok();
  }
  if (c == "clear" && pts) { pushUndo(c, t, s); trig(p, t, s) = Trig(); return ok(); }
  if (c == "param" && validT(t) && k >= 0 && k < NP) {
    pushUndo(c, t, k);
    M_.trk[t].p[k] = (int16_t)clampParam(k, v);
    return ok();
  }
  if (c == "lock" && pts && k >= 0 && k < NP) {
    pushUndo(c, t * 100 + s, k);
    Trig& g = trig(p, t, s);
    if (!g.on) { g = Trig(); g.on = 1; }
    g.lock[k] = (int8_t)clampParam(k, v);
    g.lockMask |= (1u << k);
    return ok();
  }
  if (c == "unlock" && pts && k >= 0 && k < NP) {
    pushUndo(c, t * 100 + s, k);
    trig(p, t, s).lockMask &= ~(1u << k);
    return ok();
  }
  if (c == "unlockAll" && pts) { pushUndo(c, t, s); trig(p, t, s).lockMask = 0; return ok(); }
  if ((c == "prob" || c == "cond") && pts) {
    pushUndo(c, t, s);
    Trig& g = trig(p, t, s);
    if (!g.on) { g = Trig(); g.on = 1; }
    if (c == "prob") g.prob = (uint8_t)std::max(0, std::min(100, v));
    else g.cond = (uint8_t)std::max(0, std::min(kNumConds - 1, v));
    return ok();
  }
  if (c == "select" && validT(t)) { M_.selT = t; M_.selS = validS(s) ? s : -1; return ok(); }
  if (c == "pattern" && validP(v)) {
    M_.reqPattern = v;
    M_.reqSeq++;
    M_.reqNow = 0;
    // the host is not running the plug-in (stopped transport): switch now for the page; the
    // engine does the same when it runs again (stopped = immediate)
    if (!eng_.processing()) { eng_.curPattern.store(v); eng_.queuedPattern.store(-1); }
    return ok();
  }
  if (c == "len" && validP(p)) {
    pushUndo(c, p, 0);
    M_.pat[p].len = v == 32 || v == 48 || v == 64 ? v : 16;
    if (M_.selS >= M_.pat[p].len) M_.selS = -1;
    return ok();
  }
  if (c == "copy" && validP(p)) { clip_ = std::make_unique<Pattern>(M_.pat[p]); version_++; pub = false; return ok(); }
  if (c == "paste" && validP(p) && clip_) {   // the steps and the length; the name stays
    pushUndo(c, p, 0);
    std::string nm = M_.pat[p].name;
    M_.pat[p] = *clip_;
    copyName(M_.pat[p].name, sizeof M_.pat[p].name, nm);
    return ok();
  }
  // a new pattern at the end: empty, or a copy of pattern "from"; then it goes there (at the end
  // of the loop while playing). The numbers never move: the scaletta of GL-8 calls them by number.
  if (c == "patNew") {
    if (M_.npat >= NPAT) return bad("massimo 128 pattern");
    const int from = j["from"].i(-1), now = eng_.curPattern.load();
    pushUndo(c, M_.npat, 0);
    const int n = M_.npat++;
    if (validP(from) && from != n) M_.pat[n] = M_.pat[from];
    else {
      M_.pat[n] = Pattern();
      if (validP(now)) M_.pat[n].len = M_.pat[now].len;
    }
    copyName(M_.pat[n].name, sizeof M_.pat[n].name, j["v"].str());
    M_.selS = -1;
    M_.reqPattern = n;
    M_.reqSeq++;
    M_.reqNow = 0;
    if (!eng_.processing()) { eng_.curPattern.store(n); eng_.queuedPattern.store(-1); }
    return ok();
  }
  if (c == "patName" && validP(p)) {
    pushUndo(c, p, 0);
    copyName(M_.pat[p].name, sizeof M_.pat[p].name, j["v"].str());
    return ok();
  }
  if (c == "patDel") {   // only the last one, and never the first 8
    if (M_.npat <= NPAT0 || p != M_.npat - 1) return bad("si può eliminare solo l'ultimo pattern, dal P9 in su");
    pushUndo(c, p, 0);
    M_.npat--;
    M_.selS = -1;
    patternsChanged();
    return ok();
  }
  if (c == "clearPat" && validP(p)) {
    pushUndo(c, p, 0);
    int len = M_.pat[p].len;
    std::string nm = M_.pat[p].name;
    M_.pat[p] = Pattern();
    M_.pat[p].len = len;
    copyName(M_.pat[p].name, sizeof M_.pat[p].name, nm);
    M_.selS = -1;
    return ok();
  }
  if (c == "swing") { M_.swing = std::max(50, std::min(75, v)); return ok(); }
  if (c == "vol") { M_.vol = std::max(0, std::min(100, v)); return ok(); }
  if ((c == "mute" || c == "solo") && validT(t)) {
    (c == "mute" ? M_.trk[t].mute : M_.trk[t].solo) = (uint8_t)(v != 0);
    return ok();
  }
  if (c == "name" && validT(t)) {
    std::string n = j["v"].str();
    std::memset(M_.trk[t].name, 0, sizeof M_.trk[t].name);
    std::strncpy(M_.trk[t].name, n.c_str(), sizeof M_.trk[t].name - 1);
    return ok();
  }
  if (c == "midi" && validT(t)) {
    M_.trk[t].midiCh = (uint8_t)std::max(0, std::min(16, j["ch"].i(0)));
    M_.trk[t].midiNote = (uint8_t)std::max(0, std::min(127, j["note"].i(60)));
    return ok();
  }
  if (c == "bsLights") { setBeatstepLights(v != 0); pub = false; return ok(); }   // for every PASSO-16
  if (c == "instMute") {   // the whole PASSO-16 (as Stop/Solo/Mute on the Launchpad)
    instMute_ = v != 0;
    if (!v) instSolo_ = false;
    pub = false;
    return ok();
  }
  if (c == "fill") { M_.fill = (uint8_t)(v != 0); return ok(); }
  if (c == "rec") { M_.recLive = (uint8_t)(v != 0); return ok(); }
  if (c == "iplay") { M_.internalPlay = (uint8_t)(v != 0); return ok(); }
  if (c == "padsel") { M_.padSelect = (uint8_t)(v != 0); return ok(); }
  if (c == "hit" && validT(t)) {
    Cmd cm{Cmd::HIT};
    cm.t = t;
    cm.a = j["a"].i(-1);
    cm.b = j["b"].i(-1);
    cm.vel = (float)std::max(0.0, std::min(1.0, j["vel"].d(1)));
    eng_.cmds.push(cm);
    pub = false;
    return ok();
  }
  if (c == "undo") {
    if (undo_.empty()) return bad("niente da annullare");
    uint32_t seq = M_.reqSeq;
    int rp = M_.reqPattern, st = M_.selT;
    putSnapshot(*undo_.back(), M_);
    undo_.pop_back();
    M_.reqSeq = seq; M_.reqPattern = rp; M_.selT = st; M_.selS = -1;
    undoKey_.clear();
    patternsChanged();
    return ok();
  }
  if (c == "demo") {
    pushUndo(c, 0, 0);
    uint32_t seq = M_.reqSeq;
    demoModel(M_);
    M_.reqSeq = seq + 1;
    M_.reqPattern = 0;
    for (int i = 0; i < NT; i++) if (view_[i] != builtinSample(i)) setSample(i, nullptr, "", "");
    patternsChanged();
    return ok();
  }
  // Euclidean rhythm: k hits spread as evenly as possible over the pattern's steps, rotated by r.
  // Steps that stay on keep their p-locks; steps that go off are cleared.
  if (c == "euclid" && validP(p) && validT(t)) {
    const int n = M_.pat[p].len;
    const int hitsN = std::max(0, std::min(n, j["k"].i(0)));
    const int r = ((j["r"].i(0) % n) + n) % n;
    pushUndo(c, p * 100 + t, 0);
    for (int st = 0; st < MAXS; st++) {
      Trig& g = trig(p, t, st);
      int idx = ((st - r) % n + n) % n;
      bool hit = st < n && hitsN > 0 && (idx * hitsN) % n < hitsN;
      if (hit && !g.on) { g = Trig(); g.on = 1; }
      else if (!hit && g.on) g = Trig();
    }
    return ok();
  }
  if (c == "bank") { std::string r = loadBank(j["name"].str()); if (!r.empty()) return bad(r.c_str()); return ok(); }
  if (c == "saveBank") {
    std::string r = saveBank(j["name"].str(), j["over"].i(0) != 0);
    if (r == "exists") return "{\"ok\":false,\"exists\":true,\"err\":\"esiste già una banca con questo nome\"}";
    if (!r.empty()) return bad(r.c_str());
    return ok();
  }
  if (c == "indexBank") { std::string r = indexBank(j["name"].str()); if (!r.empty()) return bad(r.c_str()); return ok(); }
  if (c == "libLoad" && validT(t)) { std::string r = loadLibraryFile(t, j["path"].str()); if (!r.empty()) return bad(r.c_str()); return ok(); }
  if (c == "choke" && validT(t)) { pushUndo(c, t, 0); M_.trk[t].choke = (uint8_t)std::max(0, std::min(4, v)); return ok(); }
  if (c == "rrMode" && validT(t)) { pushUndo(c, t, 0); M_.trk[t].rrMode = (uint8_t)std::max(0, std::min(2, v)); return ok(); }
  if (c == "rrAdd" && validT(t)) {
    int idx = -1;
    for (int i = 0; i < NRR && idx < 0; i++) if (rrName_[t][i].empty()) idx = i;
    if (idx < 0) return bad("massimo 8 suoni alternativi");
    std::string rel = j["path"].str();
    fs::path base = fs::u8path(baseDir()), full = base / fs::u8path(rel);
    if (rel.empty() || !insideDirPub(base, full)) return bad("percorso non valido");
    std::string err, d = readFile(full.u8string());
    Sample* s = d.empty() ? nullptr : parseWav((const uint8_t*)d.data(), d.size(), &err);
    if (!s) return bad(d.empty() ? "file non trovato" : err.c_str());
    setRR(t, idx, s, fs::u8path(rel).stem().u8string(), full.u8string());
    if (!M_.trk[t].rrMode) M_.trk[t].rrMode = 1;   // adding one means you want it
    return ok();
  }
  if (c == "rrRemove" && validT(t) && v >= 0 && v < NRR) { setRR(t, v, nullptr, "", ""); return ok(); }
  if (c == "rrClear" && validT(t)) { clearRR(t); return ok(); }
  if (c == "builtin" && validT(t)) { setSample(t, nullptr, "", ""); return ok(); }
  if (c == "recStart") {
    if (eng_.recording) return bad("sta già registrando");
    // sec: longest take (1..120 s, default 30). thr: start when the source goes over thr dBFS
    // (absent or <= -90 = start now). t: the track it goes to (default the selected one)
    const double sec = std::max(1.0, std::min(120.0, j["sec"].d(30)));
    const double thr = j["thr"].d(-100);
    int cap = (int)(sr_ * sec);
    Cmd cm{Cmd::REC_START};
    cm.recL = new float[cap];
    cm.recR = new float[cap];
    cm.recCap = cap;
    cm.recSrc = v == 1 ? 1 : 0;
    cm.thr = thr > -90 ? (float)std::pow(10.0, std::min(0.0, thr) / 20.0) : 0.f;
    cm.pre = (int)(sr_ * 0.01);
    recT_ = validT(t) ? t : M_.selT;
    recThr_ = cm.thr > 0;
    if (!eng_.cmds.push(cm)) { delete[] cm.recL; delete[] cm.recR; return bad("coda piena"); }
    pub = false;
    return ok();
  }
  if (c == "edit" && validT(t)) {
    std::string r = editTrack(t, j["op"].str(), j["a"].i(-1), j["b"].i(-1), j["db"].d(0));
    if (!r.empty()) return bad(r.c_str());
    pub = false;
    return ok();
  }
  if (c == "sampUndo" && validT(t)) {
    std::string r = undoSample(t);
    if (!r.empty()) return bad(r.c_str());
    pub = false;
    return ok();
  }
  if (c == "chop" && validT(t)) {
    std::string r = chop(t, j["pts"], j["end"].i(-1), j["dest"].i(0), j["choke"].i(0));
    if (!r.empty()) return bad(r.c_str());
    return ok();
  }
  if (c == "recStop") { eng_.cmds.push(Cmd{Cmd::REC_STOP}); pub = false; return ok(); }
  if (c == "import") {
    auto m = std::make_unique<Model>();
    std::string names[NT];
    if (!readModel(j["data"], *m, names, nullptr)) return bad("progetto non valido");
    pushUndo(c, 0, 0);
    uint32_t seq = M_.reqSeq;
    M_ = *m;
    M_.reqSeq = seq + 1;
    M_.reqPattern = 0;
    patternsChanged();
    return ok();
  }
  return bad("comando sconosciuto");
}

// ------------------------------------------------------------------ sampler (MPC style)

std::string Hub::transientsJson(int t, int sens) {
  if (!validT(t)) return "{\"ok\":false}";
  std::lock_guard<std::mutex> lk(mu_);
  auto pts = detectTransients(*view_[t], sens);
  std::string o = "{\"ok\":true,\"frames\":" + std::to_string(view_[t]->frames()) + ",\"sid\":" + std::to_string(sid_[t]) + ",\"pts\":[";
  for (size_t i = 0; i < pts.size(); i++) o += (i ? "," : "") + std::to_string(pts[i]);
  return o + "]}";
}

// the sound becomes track t's, saved as samples/<file> <time>.wav; the previous one can come back
void Hub::replaceSample(int t, Sample* s, const std::string& name, const std::string& file) {
  if (path_[t].size() || view_[t] == builtinSample(t)) {
    sampUndo_[t].push_back({path_[t].empty() ? std::string() : name_[t], path_[t]});
    if (sampUndo_[t].size() > 30) sampUndo_[t].erase(sampUndo_[t].begin());
  }
  // file "a/b": b.wav in the subfolder a (the chop), else "<file> <time>-<n>.wav"
  size_t sl = file.rfind('/');
  std::string path = sl == std::string::npos
                         ? samplesDir() + "/" + safeName(file) + " " + std::to_string((long long)std::time(nullptr)) + "-" +
                               std::to_string(++fileSeq_) + ".wav"
                         : samplesDir() + "/" + safeName(file.substr(0, sl)) + "/" + safeName(file.substr(sl + 1)) + ".wav";
  if (sl != std::string::npos) {
    std::error_code ec;
    fs::create_directories(fs::u8path(samplesDir() + "/" + safeName(file.substr(0, sl))), ec);
  }
  auto wav = writeWavFloat(*s);
  if (!writeFile(path, wav.data(), wav.size())) path.clear();
  setSample(t, s, name, path);
}

std::string Hub::editTrack(int t, const std::string& op, int a, int b, double db) {
  const Sample& src = *view_[t];
  if (src.frames() < 2) return "la traccia non ha un suono";
  Sample* s = copyRegion(src, 0, src.frames());
  std::string err = editSample(*s, op, a, b, db);
  if (!err.empty()) { delete s; return err; }
  std::string name = name_[t] == "Interno" ? std::string(M_.trk[t].name) : name_[t];
  replaceSample(t, s, name, name);
  return {};
}

std::string Hub::undoSample(int t) {
  if (sampUndo_[t].empty()) return "niente da annullare sul suono";
  auto prev = sampUndo_[t].back();
  sampUndo_[t].pop_back();
  if (prev.second.empty()) { setSample(t, nullptr, "", ""); return {}; }
  std::string err, d = readFile(prev.second);
  Sample* s = d.empty() ? nullptr : parseWav((const uint8_t*)d.data(), d.size(), &err);
  if (!s) return d.empty() ? "il file di prima non c'è più" : err;
  setSample(t, s, prev.first, prev.second);
  return {};
}

// slices pts[i]..pts[i+1] (the last one to end) of track t's sound go to tracks dest, dest+1, ...
// each as a WAV of its own in samples/<name> chop <time>/, with the sound settings reset so the
// whole slice plays. choke 1..4 puts them all in that choke group (one slice at a time).
std::string Hub::chop(int t, const J& pj, int end, int dest, int choke) {
  const Sample& src = *view_[t];
  const int n = src.frames();
  if (!validT(dest)) return "traccia di destinazione non valida";
  std::vector<int> pts;
  for (size_t i = 0; i < pj.size(); i++) {
    int p = pj[i].i(-1);
    if (p >= 0 && p < n) pts.push_back(p);
  }
  std::sort(pts.begin(), pts.end());
  pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
  if (pts.empty()) return "nessuna fetta";
  if (end <= pts.back() || end > n) end = n;
  const int count = std::min((int)pts.size(), NT - dest);
  std::vector<Sample*> parts;
  for (int i = 0; i < count; i++) {
    int a = pts[i], b = i + 1 < (int)pts.size() ? pts[i + 1] : end;
    if (b - a < 32) continue;
    parts.push_back(copyRegion(src, a, b));
  }
  if (parts.empty()) return "fette troppo corte";
  pushUndo("chop", t, dest);
  std::string base = name_[t] == "Interno" ? std::string(M_.trk[t].name) : name_[t];
  std::string label;   // track names: the first letters of the sound + number
  for (unsigned char ch : base) {
    if (label.size() >= 10) break;
    if (std::isalnum(ch)) label += (char)std::toupper(ch);
    else if (ch == ' ' && !label.empty() && label.back() != ' ') label += ' ';
  }
  while (!label.empty() && label.back() == ' ') label.pop_back();
  if (label.empty()) label = "CHOP";
  std::string sub = safeName(base).substr(0, 40) + " chop " + std::to_string((long long)std::time(nullptr));
  for (size_t i = 0; i < parts.size(); i++) {
    int tt = dest + (int)i;
    char num[8];
    std::snprintf(num, sizeof num, "%02d", (int)i + 1);
    clearRR(tt);
    replaceSample(tt, parts[i], base + " " + num, sub + "/" + num);
    std::string nm = label + " " + num;
    std::snprintf(M_.trk[tt].name, sizeof M_.trk[tt].name, "%s", nm.c_str());
    M_.trk[tt].p[P_START] = 0;
    M_.trk[tt].p[P_LEN] = 127;
    M_.trk[tt].p[P_SLICES] = 0;
    M_.trk[tt].p[P_SLICE] = 0;
    M_.trk[tt].p[P_REV] = 0;
    M_.trk[tt].rrMode = 0;
    if (choke >= 0) M_.trk[tt].choke = (uint8_t)std::max(0, std::min(4, choke));
  }
  return {};
}

// ------------------------------------------------------------------ banks and library
//
// A bank is a folder in Documenti/PASSO-16/banche with WAVs and banca.json:
//   {"name":"...","slots":[{"t":0,"file":"01_Kick.wav","name":"KICK","p":[16 values]}, ...]}
// "p" is optional (a bank saved from PASSO-16 has it: the kit's settings come back with it).
// A folder without banca.json gets one from its file names (indexBank).

namespace {
std::string stemOf(const std::string& file) {
  fs::path p = fs::u8path(file);
  return p.stem().u8string();
}
bool isWav(const fs::path& p) {
  std::string e = p.extension().u8string();
  for (auto& c : e) c = (char)std::tolower((unsigned char)c);
  return e == ".wav";
}
std::string lowerAlnum(const std::string& s) {
  std::string o;
  for (unsigned char c : s) if (std::isalnum(c)) o += (char)std::tolower(c);
  return o;
}
// a short track name from a file name: "01_Kick_1_A1" -> "KICK 1 A1"
std::string trackNameFromFile(const std::string& file) {
  std::string s = stemOf(file), o;
  size_t i = 0;
  while (i < s.size() && (std::isdigit((unsigned char)s[i]) || s[i] == '_' || s[i] == '-' || s[i] == ' ')) i++;
  for (; i < s.size() && o.size() < 14; i++) {
    unsigned char c = s[i];
    if (c == '_' || c == '-') c = ' ';
    if (c == ' ' && (o.empty() || o.back() == ' ')) continue;
    o += (char)(c < 0x80 ? std::toupper(c) : c);
  }
  while (!o.empty() && o.back() == ' ') o.pop_back();
  return o.empty() ? std::string("SUONO") : o;
}
bool insideDir(const fs::path& base, const fs::path& p) {
  std::error_code ec;
  fs::path b = fs::weakly_canonical(base, ec), q = fs::weakly_canonical(p, ec);
  auto bi = b.begin(), qi = q.begin();
  for (; bi != b.end(); ++bi, ++qi) if (qi == q.end() || *bi != *qi) return false;
  return true;
}
Sample* readWavFile(const std::string& path, std::string* err) {
  std::string d = readFile(path);
  if (d.empty()) { if (err) *err = "file non trovato"; return nullptr; }
  return parseWav((const uint8_t*)d.data(), d.size(), err);
}
}  // namespace

std::string Hub::banksJson() {
  std::vector<std::pair<std::string, int>> list;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(fs::u8path(banksDir()), ec)) {
    if (!e.is_directory()) continue;
    int n = 0;
    for (auto& f : fs::directory_iterator(e.path(), ec)) if (isWav(f.path())) n++;
    list.push_back({e.path().filename().u8string(), n});
  }
  std::sort(list.begin(), list.end());
  std::string cur;
  { std::lock_guard<std::mutex> lk(mu_); cur = bank_; }
  std::string o = "{\"current\":" + jsonStr(cur) + ",\"dir\":" + jsonStr(banksDir()) +
                  ",\"banks\":[{\"name\":\"Interna\",\"sounds\":16}";
  for (auto& b : list) o += ",{\"name\":" + jsonStr(b.first) + ",\"sounds\":" + std::to_string(b.second) + "}";
  return o + "]}";
}

std::string Hub::libraryJson() {
  fs::path base = fs::u8path(baseDir());
  std::vector<std::string> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
       it != end && files.size() < 3000; it.increment(ec)) {
    if (ec) break;
    if (it->is_regular_file(ec) && isWav(it->path()))
      files.push_back(it->path().lexically_relative(base).generic_u8string());
  }
  std::sort(files.begin(), files.end());
  std::string o = "{\"dir\":" + jsonStr(baseDir()) + ",\"files\":[";
  for (size_t i = 0; i < files.size(); i++) o += (i ? "," : "") + jsonStr(files[i]);
  return o + "]}";
}

std::string Hub::loadLibraryFile(int t, const std::string& rel) {
  fs::path base = fs::u8path(baseDir()), full = base / fs::u8path(rel);
  if (rel.empty() || !insideDir(base, full) || !isWav(full)) return "percorso non valido";
  std::string err;
  Sample* s = readWavFile(full.u8string(), &err);
  if (!s) return err;
  pushUndo("lib", t, 0);
  setSample(t, s, stemOf(rel), full.u8string());
  return "";
}

std::string Hub::indexBank(const std::string& name) {
  fs::path dir = fs::u8path(banksDir()) / fs::u8path(safeName(name));
  std::error_code ec;
  std::vector<std::string> files;
  for (auto& f : fs::directory_iterator(dir, ec)) if (isWav(f.path())) files.push_back(f.path().filename().u8string());
  if (files.empty()) return "nessun WAV nella banca";
  std::sort(files.begin(), files.end());
  // each track's sound, by name: the first file that fits goes there, the rest fill the free tracks
  static const char* keys[NT][6] = {
      {"kick", "bassdrum", "bd", "cassa", "", ""},   {"snare", "rullante", "sd", "", "", ""},
      {"clap", "handclap", "", "", "", ""},          {"hatclosed", "closedhat", "closed", "chh", "hihat", "hat"},
      {"hatopen", "openhat", "open", "ohh", "", ""}, {"tomlow", "lowtom", "tomlo", "floortom", "", ""},
      {"tomhigh", "hightom", "tomhi", "tommid", "midtom", "tom"},
      {"rim", "stick", "", "", "", ""},              {"cowbell", "bell", "campana", "", "", ""},
      {"shaker", "shake", "tamb", "maracas", "", ""}, {"crash", "cymbal", "ride", "piatto", "", ""},
      {"zap", "laser", "fx", "", "", ""},            {"bass", "sub", "808", "basso", "", ""},
      {"stab", "chord", "pad", "synth", "", ""},     {"blip", "perc", "conga", "bongo", "wood", ""},
      {"riser", "sweep", "noise", "impact", "uplift", ""}};
  static const int order[NT] = {4, 3, 0, 1, 2, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};   // open hat before closed
  std::string slot[NT];
  std::vector<std::string> rest;
  for (auto& f : files) {
    std::string n = lowerAlnum(stemOf(f));
    bool loopish = n.find("loop") != std::string::npos || n.find("demo") != std::string::npos;
    int got = -1;
    for (int oi = 0; oi < NT && got < 0 && !loopish; oi++) {
      int t = order[oi];
      if (!slot[t].empty()) continue;
      for (const char* k : keys[t]) if (*k && n.find(k) != std::string::npos) { got = t; break; }
    }
    if (got >= 0) slot[got] = f;
    else rest.push_back(f);
  }
  std::stable_partition(rest.begin(), rest.end(), [](const std::string& f) {   // loops last
    std::string n = lowerAlnum(stemOf(f));
    return n.find("loop") == std::string::npos && n.find("demo") == std::string::npos;
  });
  size_t ri = 0;
  for (int t = 0; t < NT && ri < rest.size(); t++) if (slot[t].empty()) slot[t] = rest[ri++];
  std::string o = "{\"name\":" + jsonStr(dir.filename().u8string()) + ",\"slots\":[";
  bool first = true;
  for (int t = 0; t < NT; t++) {
    if (slot[t].empty()) continue;
    o += std::string(first ? "" : ",") + "{\"t\":" + std::to_string(t) + ",\"file\":" + jsonStr(slot[t]) +
         ",\"name\":" + jsonStr(trackNameFromFile(slot[t])) + "}";
    first = false;
  }
  o += "]}";
  if (!writeFile((dir / "banca.json").u8string(), o.data(), o.size())) return "non riesco a scrivere banca.json";
  return "";
}

Hub::Kit::~Kit() {
  for (auto& sl : slot) {
    delete sl.s;
    for (auto* r : sl.rr) delete r;
  }
}

// A bank from disk into k: the sounds read, the kit's settings. Nothing of the model or the engine
// changes here (no lock needed): applyKit puts it in.
std::string Hub::prepareKit(const std::string& name, Kit& k) {
  k.bank = name;
  if (name == "Interna") {
    k.interna = true;
    for (int t = 0; t < NT; t++) {
      Kit::Slot& sl = k.slot[t];
      sl.set = true;
      sl.trackName = defaultTrackName(t);
      for (int p = 0; p < NP; p++) sl.p[p] = (int16_t)kParams[p].def;
    }
    return "";
  }
  fs::path dir = fs::u8path(banksDir()) / fs::u8path(safeName(name));
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return "banca non trovata";
  if (!fs::exists(dir / "banca.json", ec)) {
    std::string r = indexBank(name);
    if (!r.empty()) return r;
  }
  J j;
  if (!parseJson(readFile((dir / "banca.json").u8string()), j) || j["slots"].t != J::ARR) return "banca.json non valido";
  int loaded = 0;
  for (size_t i = 0; i < j["slots"].size(); i++) {
    const J& js = j["slots"][i];
    int t = js["t"].i(-1);
    std::string file = js["file"].str();
    if (!validT(t) || file.empty()) continue;
    fs::path full = dir / fs::u8path(file);
    if (!insideDir(dir, full)) continue;
    Sample* smp = readWavFile(full.u8string(), nullptr);
    if (!smp) continue;
    Kit::Slot& sl = k.slot[t];
    delete sl.s;   // (the same track twice in banca.json: the last one)
    for (auto*& r : sl.rr) { delete r; r = nullptr; }
    sl.set = true;
    sl.s = smp;
    sl.name = stemOf(file);
    sl.path = full.u8string();
    sl.trackName = js["name"].str(trackNameFromFile(file));
    for (int p = 0; p < NP; p++)   // the kit's settings, or the defaults (no leftovers from the old kit)
      sl.p[p] = (int16_t)clampParam(p, p < (int)js["p"].size() ? js["p"][(size_t)p].i(kParams[p].def) : kParams[p].def);
    sl.choke = (uint8_t)std::max(0, std::min(4, js["choke"].i(0)));
    sl.rrMode = (uint8_t)std::max(0, std::min(2, js["rrMode"].i(0)));
    for (size_t r = 0; r < js["rr"].size() && r < (size_t)NRR; r++) {
      fs::path rf = dir / fs::u8path(js["rr"][r].str());
      if (!insideDir(dir, rf)) continue;
      if (Sample* rs = readWavFile(rf.u8string(), nullptr)) {
        sl.rr[r] = rs;
        sl.rrName[r] = stemOf(rf.u8string());
        sl.rrPath[r] = rf.u8string();
      }
    }
    loaded++;
  }
  if (!loaded) return "nessun suono caricato dalla banca";
  k.bank = dir.filename().u8string();
  return "";
}

// mu_ held: the prepared kit goes in (one undo step); its sounds now belong to the engine
void Hub::applyKit(Kit& k) {
  pushUndo("bank", 0, 0);
  for (int t = 0; t < NT; t++) {
    Kit::Slot& sl = k.slot[t];
    if (!sl.set) continue;   // a track the bank does not name keeps its sound
    if (sl.s) setSample(t, sl.s, sl.name, sl.path);
    else setSample(t, nullptr, "", "");
    sl.s = nullptr;
    Track& tk = M_.trk[t];
    std::memset(tk.name, 0, sizeof tk.name);
    std::strncpy(tk.name, sl.trackName.c_str(), sizeof tk.name - 1);
    for (int p = 0; p < NP; p++) tk.p[p] = sl.p[p];
    tk.choke = sl.choke;
    tk.rrMode = sl.rrMode;
    clearRR(t);
    for (int r = 0; r < NRR; r++)
      if (sl.rr[r]) { setRR(t, r, sl.rr[r], sl.rrName[r], sl.rrPath[r]); sl.rr[r] = nullptr; }
  }
  setBankName(k.bank);
}

namespace {
std::mutex gBankNamesMu;
std::vector<std::string> gBankNames;
double gBankNamesAt = -100;
}  // namespace

std::vector<std::string> Hub::bankNames() {
  std::lock_guard<std::mutex> lk(gBankNamesMu);
  double now = nowSec();
  if (now - gBankNamesAt < 1.0 && !gBankNames.empty()) return gBankNames;
  std::vector<std::string> list;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(fs::u8path(banksDir()), ec))
    if (e.is_directory(ec)) list.push_back(e.path().filename().u8string());
  std::sort(list.begin(), list.end());   // the order of banksJson (the page)
  list.insert(list.begin(), "Interna");
  gBankNames = list;
  gBankNamesAt = now;
  return list;
}

void Hub::setBankName(const std::string& name) {
  bank_ = name;
  {
    std::lock_guard<std::mutex> lk(gBankNamesMu);
    gBankNamesAt = -100;   // a bank saved just now: in the list
  }
  auto names = bankNames();
  int idx = -1;
  for (size_t i = 0; i < names.size(); i++) if (names[i] == name) { idx = (int)i; break; }
  bankIdx_.store(idx);
  bankSeq_.fetch_add(1);
}

// pump thread: "Banca" from the host. The files are read here, without the lock; the kit goes in
// on KIT_GO (the last step of the loop), or right away when it's stopped
void Hub::pumpBank() {
  uint32_t seq = bankReqSeq_.load();
  if (seq == bankDone_) return;
  bankBusy_ = true;
  bankDone_ = seq;
  struct Busy { std::atomic<bool>& b; ~Busy() { b = false; } } busy{bankBusy_};
  int req = bankReq_.load();
  const int64_t at = bankReqAt_.load();
  auto names = bankNames();
  if (req < 0 || req >= (int)names.size()) return;
  const std::string name = names[(size_t)req];
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (name == bank_ && !pendingKit_) return;   // already that one
  }
  auto k = std::make_unique<Kit>();
  std::string err = prepareKit(name, *k);
  std::lock_guard<std::mutex> lk(mu_);
  if (!err.empty()) { bankErr_ = name + ": " + err; return; }
  bankErr_.clear();
  pendingKit_ = std::move(k);
  Cmd c{Cmd::KIT_ARM};
  c.at = at;
  if (eng_.processing() && eng_.rolling.load() && eng_.cmds.push(c)) return;
  applyKit(*pendingKit_);
  pendingKit_.reset();
  publish();
}

std::string Hub::loadBank(const std::string& name) {
  Kit k;
  std::string r = prepareKit(name, k);
  if (!r.empty()) return r;
  pendingKit_.reset();   // the page's choice wins over one waiting for the end of the loop
  applyKit(k);
  return "";
}

std::string Hub::saveBank(const std::string& name, bool overwrite) {
  std::string nm = safeName(name);
  if (nm == "Interna") return "il nome Interna è riservato";
  fs::path dir = fs::u8path(banksDir()) / fs::u8path(nm);
  std::error_code ec;
  if (fs::exists(dir, ec) && !overwrite) return "exists";
  fs::create_directories(dir, ec);
  std::string o = "{\"name\":" + jsonStr(nm) + ",\"slots\":[";
  for (int t = 0; t < NT; t++) {
    const Track& tk = M_.trk[t];
    std::string tname(tk.name, strnlen(tk.name, sizeof tk.name));
    char pre[8];
    std::snprintf(pre, sizeof pre, "%02d_", t + 1);
    std::string file = pre + safeName(tname.empty() ? std::string("suono") : tname) + ".wav";
    std::string dest = (dir / fs::u8path(file)).u8string();
    // the original file if there is one (keeps its format), else the sound as it is in memory
    std::string orig = path_[t].empty() ? std::string() : readFile(path_[t]);
    bool okw = false;
    if (!orig.empty()) {
      std::unique_ptr<Sample> check(parseWav((const uint8_t*)orig.data(), orig.size()));
      if (check) okw = writeFile(dest, orig.data(), orig.size());
    }
    if (!okw) {
      auto wav = writeWavFloat(*view_[t]);
      if (!writeFile(dest, wav.data(), wav.size())) return "non riesco a scrivere i file della banca";
    }
    std::string rrList;
    for (int i = 0, n = 0; i < NRR; i++) {
      if (rrName_[t][i].empty()) continue;
      char rpre[16];
      std::snprintf(rpre, sizeof rpre, "%02d_rr%d_", t + 1, ++n);
      std::string rfile = rpre + safeName(rrName_[t][i]) + ".wav";
      std::string rorig = readFile(rrPath_[t][i]);
      if (rorig.empty() || !writeFile((dir / fs::u8path(rfile)).u8string(), rorig.data(), rorig.size())) continue;
      rrList += (rrList.empty() ? "" : ",") + jsonStr(rfile);
    }
    o += std::string(t ? "," : "") + "{\"t\":" + std::to_string(t) + ",\"file\":" + jsonStr(file) +
         ",\"name\":" + jsonStr(tname) + ",\"choke\":" + std::to_string(tk.choke) +
         ",\"rrMode\":" + std::to_string(tk.rrMode) + ",\"rr\":[" + rrList + "],\"p\":[";
    for (int k = 0; k < NP; k++) o += (k ? "," : "") + std::to_string(tk.p[k]);
    o += "]}";
  }
  o += "]}";
  if (!writeFile((dir / "banca.json").u8string(), o.data(), o.size())) return "non riesco a scrivere banca.json";
  setBankName(nm);
  version_++;
  return "";
}

std::string Hub::importBankFile(const std::string& bank, const std::string& file, const std::string& wav) {
  std::string err;
  std::unique_ptr<Sample> s(parseWav((const uint8_t*)wav.data(), wav.size(), &err));
  if (!s) return "{\"ok\":false,\"err\":" + jsonStr(err) + "}";
  std::string b = safeName(bank);
  if (b == "Interna") return "{\"ok\":false,\"err\":\"il nome Interna è riservato\"}";
  fs::path dir = fs::u8path(banksDir()) / fs::u8path(b);
  std::error_code ec;
  fs::create_directories(dir, ec);
  std::string dest = (dir / fs::u8path(safeName(stemOf(file)) + ".wav")).u8string();
  if (!writeFile(dest, wav.data(), wav.size())) return "{\"ok\":false,\"err\":\"non riesco a scrivere il file\"}";
  return "{\"ok\":true}";
}

}  // namespace passo
