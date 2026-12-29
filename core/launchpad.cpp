#include "launchpad.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>

#include "hub.h"

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace passo {

namespace {
bool gFake = false;
double nowSec() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}
const uint8_t kHead[] = {0xF0, 0x00, 0x20, 0x29, 0x02, 0x0D};   // Launchpad Mini [MK3]

// one colour per PASSO-16, so you see which drum you are on
const Launchpad::Rgb kInst[6] = {{127, 40, 0}, {0, 45, 127}, {0, 110, 20}, {110, 0, 90}, {110, 90, 0}, {0, 100, 100}};
const Launchpad::Rgb kWhite{127, 127, 127}, kOff{0, 0, 0}, kStep{3, 3, 3}, kBeat{9, 9, 9}, kPlay{28, 28, 28};
Launchpad::Rgb dim(Launchpad::Rgb c, int pct) {
  auto f = [pct](uint8_t v) { return (uint8_t)(v ? std::max(1, v * pct / 100) : 0); };
  return {f(c.r), f(c.g), f(c.b)};
}
int padAt(int row, int col) { return (8 - row) * 10 + col + 1; }   // row 0 = the top one
}  // namespace

void Launchpad::fakeDevice(bool present) { gFake = present; }

// ------------------------------------------------------------------ the MIDI ports
#ifdef _WIN32
struct Launchpad::Port {
  bool fake = false;
  HMIDIIN in = nullptr;
  HMIDIOUT out = nullptr;

  // Its two ports are "LPMiniMK3 MIDI" (for DAWs) and "MIDIIN2 (LPMiniMK3 MIDI)" /
  // "MIDIOUT2 (...)", the one that carries the buttons and the lights. Newer drivers may call them
  // "... DAW" and "... MIDI": never the DAW one if there is another.
  static int score(std::string n) {
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (n.find("lpminimk3") == std::string::npos && n.find("launchpad mini mk3") == std::string::npos) return 0;
    if (n.find("midiin2") != std::string::npos || n.find("midiout2") != std::string::npos) return 4;
    if (n.find("daw") != std::string::npos) return 1;
    return 2;
  }
  static void CALLBACK onIn(HMIDIIN, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR) {
    if (msg != MIM_DATA) return;
    const int st = (int)(p1 & 0xF0), d1 = (int)(p1 >> 8 & 127), d2 = (int)(p1 >> 16 & 127);
    if (st != 0x90 && st != 0x80 && st != 0xB0) return;
    ((Launchpad*)user)->in_.push({(uint8_t)d1, st != 0x80 && d2 > 0});
  }
  // "" = open, else why not
  std::string open(Launchpad* lp) {
    int bi = -1, bs = 0, bo = -1, os = 0;
    for (UINT i = 0, n = midiInGetNumDevs(); i < n; i++) {
      MIDIINCAPSA c;
      if (midiInGetDevCapsA(i, &c, sizeof c) != MMSYSERR_NOERROR) continue;
      int s = score(c.szPname);
      if (s > bs) { bs = s; bi = (int)i; }
    }
    for (UINT i = 0, n = midiOutGetNumDevs(); i < n; i++) {
      MIDIOUTCAPSA c;
      if (midiOutGetDevCapsA(i, &c, sizeof c) != MMSYSERR_NOERROR) continue;
      int s = score(c.szPname);
      if (s > os) { os = s; bo = (int)i; }
    }
    if (bi < 0 || bo < 0) return "Launchpad non trovato";
    if (midiOutOpen(&out, (UINT)bo, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
      out = nullptr;
      return "Launchpad occupato: in REAPER, Preferences > MIDI Devices, disattiva l'uscita MIDIOUT2 (LPMiniMK3 MIDI)";
    }
    if (midiInOpen(&in, (UINT)bi, (DWORD_PTR)&Port::onIn, (DWORD_PTR)lp, CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
      in = nullptr;
      close();
      return "Launchpad occupato: in REAPER, Preferences > MIDI Devices, disattiva l'ingresso MIDIIN2 (LPMiniMK3 MIDI)";
    }
    midiInStart(in);
    return "";
  }
  bool sysex(const std::vector<uint8_t>& d) {
    if (!out) return false;
    MIDIHDR h;
    std::memset(&h, 0, sizeof h);
    h.lpData = (LPSTR)d.data();
    h.dwBufferLength = h.dwBytesRecorded = (DWORD)d.size();
    if (midiOutPrepareHeader(out, &h, sizeof h) != MMSYSERR_NOERROR) return false;
    bool ok = midiOutLongMsg(out, &h, sizeof h) == MMSYSERR_NOERROR;
    for (int i = 0; ok && !(h.dwFlags & MHDR_DONE); i++) {
      if (i >= 300) ok = false;
      Sleep(1);
    }
    if (!ok) midiOutReset(out);              // gives the buffer back
    for (int i = 0; i < 100 && midiOutUnprepareHeader(out, &h, sizeof h) == MIDIERR_STILLPLAYING; i++) Sleep(1);
    return ok;
  }
  void close() {
    if (in) { midiInStop(in); midiInReset(in); midiInClose(in); in = nullptr; }
    if (out) { midiOutReset(out); midiOutClose(out); out = nullptr; }
  }
};
#else
struct Launchpad::Port {
  bool fake = false;
  std::string open(Launchpad*) { return "Launchpad non trovato"; }
  bool sysex(const std::vector<uint8_t>&) { return false; }
  void close() {}
};
#endif

Launchpad::Launchpad() = default;
Launchpad& Launchpad::get() {
  static Launchpad* l = new Launchpad();   // never destroyed (see Router)
  return *l;
}

void Launchpad::acquire() {
  std::lock_guard<std::mutex> lk(lifeMu_);
  if (users_++ > 0) return;
  run_ = true;
  th_ = std::thread([this] { loop(); });
}

void Launchpad::release() {
  std::lock_guard<std::mutex> lk(lifeMu_);
  if (--users_ > 0) return;
  run_ = false;
  if (th_.joinable()) th_.join();
}

std::string Launchpad::status() { std::lock_guard<std::mutex> lk(mu_); return status_; }

bool Launchpad::open() {
  auto p = std::make_unique<Port>();
  p->fake = gFake;
  std::string err = p->fake ? "" : p->open(this);
  if (err.empty() && !p->fake) {
    std::vector<uint8_t> m(kHead, kHead + 6);
    m.insert(m.end(), {0x0E, 0x01, 0xF7});               // programmer mode: every button and light is ours
    if (!p->sysex(m)) { p->close(); err = "Launchpad scollegato"; }
  }
  std::lock_guard<std::mutex> lk(mu_);
  status_ = err.empty() ? "Launchpad collegato" : err;
  if (!err.empty()) return false;
  port_ = std::move(p);
  return true;
}

void Launchpad::close() {
  if (!port_) return;
  if (!port_->fake) {
    std::vector<uint8_t> m(kHead, kHead + 6);
    m.insert(m.end(), {0x0E, 0x00, 0xF7});               // back to its own mode
    port_->sysex(m);
  }
  port_->close();
  port_.reset();
}

// the lights that changed (all: every one of them, also to notice that it was unplugged)
void Launchpad::sendFrame(bool all) {
  std::vector<uint8_t> m(kHead, kHead + 6);
  m.push_back(0x03);
  size_t n0 = m.size();
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (int i = 11; i < 99; i++) {
      if (i % 10 == 0 || (!all && want_[i] == shown_[i])) continue;
      const Rgb& c = want_[i];
      m.insert(m.end(), {0x03, (uint8_t)i, c.r, c.g, c.b});
      shown_[i] = c;
    }
  }
  if (m.size() == n0) return;
  m.push_back(0xF7);
  if (port_->fake || port_->sysex(m)) return;
  port_->close();
  port_.reset();
  std::lock_guard<std::mutex> lk(mu_);
  status_ = "Launchpad scollegato";
}

void Launchpad::loop() {
  while (run_) {
    Hub::updateSilent();                     // mute / solo between the PASSO-16s, also without a Launchpad
    const double t = nowSec();
    if (!port_) {
      if (t >= retryAt_) { retryAt_ = t + 2; fullAt_ = 0; stopAt_ = 0; open(); }
      Press p;
      if (!port_) while (in_.pop(p)) {}
    }
    if (port_) {
      list_ = Hub::instances();
      if (!list_.empty() && std::find(list_.begin(), list_.end(), inst_.load()) == list_.end()) {
        // the first one, or the one just before the one that was taken away
        int best = list_.front();
        for (int n : list_) if (n < inst_.load()) best = n;
        inst_ = best;
      }
      Press p;
      while (in_.pop(p)) press(p.button, p.down);
      if (stopAt_ > 0 && t - stopAt_ >= 1.0) { stopAt_ = 0; Hub::padSolo(stopInst_); }
      draw();
      const bool all = t >= fullAt_;
      if (all) fullAt_ = t + 3;
      sendFrame(all);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
  }
  close();
}

int Launchpad::neighbour(int dir) {
  auto it = std::find(list_.begin(), list_.end(), inst_.load());
  if (it == list_.end()) return 0;
  if (dir < 0) return it == list_.begin() ? 0 : *(it - 1);
  return ++it == list_.end() ? 0 : *it;
}

void Launchpad::goPattern(int n) {
  if (n < 0 || n >= view_.npat) return;
  askPat_ = n;
  askPatAt_ = nowSec();
  Hub::padCommand(inst_, "{\"c\":\"pattern\",\"v\":" + std::to_string(n) + "}");
}

void Launchpad::goBank(int n) {
  if (n < 0 || n >= view_.nbanks) return;
  askBank_ = n;
  askBankAt_ = nowSec();
  Hub::padBank(inst_, n);
}

void Launchpad::press(int b, bool down) {
  if (b == STOP) {
    if (down) { stopAt_ = nowSec(); stopInst_ = inst_; }
    else if (stopAt_ > 0) {                  // let go before the second: mute
      if (nowSec() - stopAt_ < 1.0) Hub::padMute(stopInst_); else Hub::padSolo(stopInst_);
      stopAt_ = 0;
    }
    return;
  }
  if (!down) return;
  if (!Hub::padView(inst_, view_)) return;
  const int pat = askPat_ >= 0 ? askPat_ : view_.queued >= 0 ? view_.queued : view_.pat;
  const int bank = askBank_ >= 0 ? askBank_ : view_.bankNext >= 0 ? view_.bankNext : view_.bank;
  if (b == SESSION) { section_ = section_ == PATTERNS ? STEPS : PATTERNS; return; }
  if (b == DRUMS) { section_ = section_ == BANKS ? STEPS : BANKS; return; }
  if (b == ARROW1 || b == ARROW2) { half_ = b == ARROW2; return; }
  if (b == LEFT || b == RIGHT) {
    const int d = b == LEFT ? -1 : 1;
    if (section_ == PATTERNS) goPattern(pat + d);
    else if (section_ == STEPS) page_ = std::max(0, std::min(view_.len / 8 - 1, page_ + d));
    return;
  }
  if (b == UP || b == DOWN) {
    const int d = b == UP ? -1 : 1;
    if (section_ == BANKS) goBank(bank + d);
    else if (section_ == STEPS) {
      if (int n = neighbour(d)) { inst_ = n; askPat_ = askBank_ = -1; }
    }
    return;
  }
  const int row = 8 - b / 10, col = b % 10 - 1;   // row 0 = the top one
  if (row < 0 || row > 7 || col < 0 || col > 7) return;
  if (section_ == PATTERNS) goPattern(pat / 64 * 64 + row * 8 + col);
  else if (section_ == BANKS) goBank(row * 8 + col);
  else {
    const int s = page_ * 8 + col;
    if (s < view_.len && view_.locked) { denyPad_ = b; denyUntil_ = nowSec() + 0.25; }
    else if (s < view_.len)
      Hub::padCommand(inst_, "{\"c\":\"toggle\",\"p\":" + std::to_string(view_.pat) + ",\"t\":" +
                                 std::to_string(half_ * 8 + row) + ",\"s\":" + std::to_string(s) + "}");
  }
}

void Launchpad::draw() {
  for (auto& c : want_) c = kOff;
  if (viewInst_ != inst_) { view_ = PadView(); viewInst_ = inst_; }
  if (!Hub::padView(inst_, view_)) return;
  const PadView& v = view_;
  const double t = nowSec();
  // what was asked: until the engine has it (or it never will)
  if (askPat_ >= 0 && (v.queued == askPat_ || (v.queued < 0 && v.pat == askPat_) || t - askPatAt_ > 0.4)) askPat_ = -1;
  if (askBank_ >= 0 && (v.bankNext == askBank_ || (v.bankNext < 0 && v.bank == askBank_) || t - askBankAt_ > 0.4)) askBank_ = -1;
  page_ = std::max(0, std::min(v.len / 8 - 1, page_));
  const int nInst = (int)(std::find(list_.begin(), list_.end(), inst_.load()) - list_.begin());
  const Rgb c = kInst[nInst % 6];
  const bool blink = std::fmod(t, 0.3) < 0.15;
  const int pat = askPat_ >= 0 ? askPat_ : v.queued >= 0 ? v.queued : v.pat;
  const int bank = askBank_ >= 0 ? askBank_ : v.bankNext >= 0 ? v.bankNext : v.bank;

  if (section_ == STEPS) {
    for (int row = 0; row < 8; row++) {
      const int tr = half_ * 8 + row;
      const bool aud = !v.silent && (v.audible >> tr & 1);
      for (int col = 0; col < 8; col++) {
        const int s = page_ * 8 + col;
        if (s >= v.len) continue;
        const bool on = v.on[tr] >> s & 1, here = s == v.step;
        want_[padAt(row, col)] = on ? (here && aud ? kWhite : dim(c, aud ? 100 : 12)) : here ? kPlay : col % 4 ? kStep : kBeat;
      }
    }
    if (denyPad_ && t < denyUntil_) want_[denyPad_] = {127, 0, 0};
    want_[LEFT] = page_ > 0 ? c : kOff;
    want_[RIGHT] = page_ < v.len / 8 - 1 ? c : kOff;
    want_[UP] = neighbour(-1) ? c : kOff;
    want_[DOWN] = neighbour(1) ? c : kOff;
    want_[ARROW1] = half_ == 0 ? c : dim(c, 10);
    want_[ARROW2] = half_ == 1 ? c : dim(c, 10);
  } else if (section_ == PATTERNS) {
    const int first = pat / 64 * 64;
    for (int i = 0; i < 64 && first + i < v.npat; i++) {
      const int p = first + i;
      Rgb x = v.filled[p] ? dim(c, 20) : kBeat;
      if (p == v.pat) x = c;
      if (p == pat && pat != v.pat) x = blink ? kWhite : dim(c, 20);     // on its way: at the end of the loop
      want_[padAt(i / 8, i % 8)] = x;
    }
    want_[LEFT] = pat > 0 ? kWhite : kOff;
    want_[RIGHT] = pat < v.npat - 1 ? kWhite : kOff;
  } else {
    for (int i = 0; i < 64 && i < v.nbanks; i++) {
      Rgb x = dim(c, 20);
      if (i == v.bank) x = c;
      if (i == bank && bank != v.bank) x = blink ? kWhite : dim(c, 20);
      want_[padAt(i / 8, i % 8)] = x;
    }
    want_[UP] = bank > 0 ? kWhite : kOff;
    want_[DOWN] = bank < v.nbanks - 1 ? kWhite : kOff;
  }
  want_[SESSION] = section_ == PATTERNS ? kWhite : kBeat;
  want_[DRUMS] = section_ == BANKS ? kWhite : kBeat;
  // red = muted, blue = solo, dark red = silent because another one is in solo
  want_[STOP] = v.solo ? Rgb{0, 60, 127} : v.mute ? Rgb{127, 0, 0} : v.silent ? Rgb{30, 0, 0} : kBeat;
}

}  // namespace passo
