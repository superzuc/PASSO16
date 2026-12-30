// Hub + engine without HTTP: commands, live rec, BeatStep CC, samples, saved state.
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <cstdio>
#include <thread>
#include <vector>
#include "../core/hub.h"
#include "httplib.h"
using namespace passo;
#ifndef PASSO_REAL_PAGE
namespace passo { const std::string& builtinPage() { static std::string s = "<html></html>"; return s; } }
#endif
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); std::fflush(stdout); fails++; } } while (0)
static void run(Engine& e, Transport& tr, int blocks, std::vector<MidiIn> midi = {}) {
  std::vector<float> L(256), R(256); std::vector<MidiOut> mo;
  for (int b = 0; b < blocks; b++) {
    e.process(tr, b == 0 && !midi.empty() ? midi.data() : nullptr, b == 0 ? (int)midi.size() : 0, nullptr, nullptr, L.data(), R.data(), 256, &mo);
    if (tr.playing) tr.ppq += 256 / tr.sampleRate * tr.tempo / 60.0;
  }
}
int main() {
#ifdef _WIN32
  _putenv_s("PASSO16_HOME", "passo16home");
#else
  setenv("PASSO16_HOME", "/tmp/passo16home", 1);
#endif
  PadLeds::fakeDevice(true);
  auto ep = std::make_unique<Engine>(); Engine& e = *ep; e.prepare(48000, 256);
  auto hp = std::make_unique<Hub>(e); Hub& h = *hp; h.setSampleRate(48000); h.start(18092);
  Transport tr; tr.sampleRate = 48000; tr.tempo = 120; tr.ppqValid = true;
  CHECK(h.port() >= 18092);
  // the BeatStep's lights: off by default (it may be the mixer of GL-8), nothing is sent to it
  {
    Hub::setBeatstepLights(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const size_t n0 = h.ledLog().size();
    run(e, tr, 1, {{0, 0x90, 36, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(h.ledLog().size() == n0 && h.pollJson().find("\"bl\":0") != std::string::npos);
    h.command("{\"c\":\"bsLights\",\"v\":1}"); std::this_thread::sleep_for(std::chrono::milliseconds(100));
    run(e, tr, 1, {{0, 0x90, 36, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(h.ledLog().size() >= n0 + 2 && h.pollJson().find("\"bl\":1") != std::string::npos);
    // turned off while a pad is lit: it goes dark, then nothing more
    run(e, tr, 1, {{0, 0x90, 36, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(30));
    h.command("{\"c\":\"bsLights\",\"v\":0}"); std::this_thread::sleep_for(std::chrono::milliseconds(150));
    auto log = h.ledLog(); CHECK(!log.empty() && (log.back().first & 0xF0) == 0x80);
    h.command("{\"c\":\"bsLights\",\"v\":1}"); std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(h.command("{\"c\":\"toggle\",\"p\":0,\"t\":5,\"s\":3}").find("\"ok\":true") != std::string::npos);
  run(e, tr, 1);
  CHECK(e.models.front().pat[0].tr[5][3].on == 1);
  h.command("{\"c\":\"lock\",\"p\":0,\"t\":5,\"s\":3,\"k\":0,\"v\":7}");
  run(e, tr, 1);
  CHECK(e.models.front().pat[0].tr[5][3].locked(0) && e.models.front().pat[0].tr[5][3].lock[0] == 7);
  CHECK(h.command("{\"c\":\"undo\"}").find("true") != std::string::npos);
  run(e, tr, 1);
  CHECK(!e.models.front().pat[0].tr[5][3].locked(0));
  CHECK(h.command("{\"c\":\"bogus\"}").find("false") != std::string::npos);
  CHECK(h.command("not json").find("false") != std::string::npos);
  // BeatStep encoder 1 (CC 20) on track 2
  h.command("{\"c\":\"select\",\"t\":2,\"s\":-1}"); run(e, tr, 1);
  run(e, tr, 1, {{0, 0xB0, 20, 127}});
  std::this_thread::sleep_for(std::chrono::milliseconds(50)); run(e, tr, 1);
  CHECK(e.models.front().trk[2].p[P_TUNE] == 24);
  // live rec: rec on, playing, pad 1 (note 36) right on beat 2 (step 4)
  h.command("{\"c\":\"rec\",\"v\":1}"); h.command("{\"c\":\"clearPat\",\"p\":0}"); run(e, tr, 1);
  tr.playing = true; tr.ppq = 0; run(e, tr, 1);
  tr.ppq = 0.999; run(e, tr, 1, {{10, 0x90, 36, 100}});
  std::this_thread::sleep_for(std::chrono::milliseconds(50)); run(e, tr, 1);
  CHECK(e.models.front().pat[0].tr[0][4].on == 1);
  tr.playing = false; run(e, tr, 1);
  // host not calling process(): the page still sees the pattern change right away
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  h.command("{\"c\":\"pattern\",\"v\":5}");
  CHECK(e.curPattern == 5 && h.pollJson().find("\"live\":0") != std::string::npos);
  run(e, tr, 1);
  CHECK(e.curPattern == 5);
  // pattern switch while stopped: immediate
  h.command("{\"c\":\"pattern\",\"v\":3}"); run(e, tr, 1);
  CHECK(e.curPattern == 3);
  // sample upload
  Sample s; s.sr = 44100; s.L.assign(4410, 0.5f); s.R.assign(4410, 0.5f);
  auto w = writeWavFloat(s);
  CHECK(h.loadSampleWav(7, "prova", std::string(w.begin(), w.end())).find("true") != std::string::npos);
  run(e, tr, 1);
  CHECK(e.sampleFrames[7] == 4410);
  CHECK(h.stateJson().find("\"prova\"") != std::string::npos);
  CHECK(h.waveJson(7, 100).find("0.500") != std::string::npos);
  // saved state round trip
  std::string saved = h.saveState();
  h.command("{\"c\":\"demo\"}"); run(e, tr, 2);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(h.loadState(saved)); run(e, tr, 1);
  CHECK(e.sampleFrames[7] == 4410);
  CHECK(e.models.front().pat[0].tr[0][4].on == 1);
  CHECK(e.models.front().trk[2].p[P_TUNE] == 24);
  // resample 0.2 s of output
  h.command("{\"c\":\"select\",\"t\":9}"); h.command("{\"c\":\"hit\",\"t\":0}");
  h.command("{\"c\":\"recStart\",\"v\":0}"); run(e, tr, 2);
  h.command("{\"c\":\"hit\",\"t\":0}"); run(e, tr, 40);
  h.command("{\"c\":\"recStop\"}"); run(e, tr, 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(60)); run(e, tr, 1);
  CHECK(e.sampleFrames[9] > 2000 && e.sampleFrames[9] < 48000);
  // euclid: 5 hits over 16 steps, then rotated by 2
  h.command("{\"c\":\"euclid\",\"p\":2,\"t\":4,\"k\":5,\"r\":0}"); run(e, tr, 1);
  { int c = 0, first = -1; for (int s = 0; s < 16; s++) if (e.models.front().pat[2].tr[4][s].on) { c++; if (first < 0) first = s; }
    CHECK(c == 5 && first == 0); }
  h.command("{\"c\":\"euclid\",\"p\":2,\"t\":4,\"k\":5,\"r\":2}"); run(e, tr, 1);
  { int c = 0, first = -1; for (int s = 0; s < 16; s++) if (e.models.front().pat[2].tr[4][s].on) { c++; if (first < 0) first = s; }
    CHECK(c == 5 && first == 2); }
  // playing a pad selects its track (padSelect on by default)
  run(e, tr, 1, {{0, 0x90, 36 + 12, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().selT == 12);
  h.command("{\"c\":\"padsel\",\"v\":0}"); run(e, tr, 1);
  run(e, tr, 1, {{0, 0x90, 36 + 1, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().selT == 12);
  h.command("{\"c\":\"padsel\",\"v\":1}"); run(e, tr, 1);
  // BeatStep pads on channel 2/3/4: select, mute, solo; big knob (CC 7) = pattern
  run(e, tr, 1, {{0, 0x91, 36 + 6, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().selT == 6 && e.padMode == 1);
  run(e, tr, 1, {{0, 0x92, 36 + 3, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().trk[3].mute == 1 && e.padMode == 2);
  run(e, tr, 1, {{0, 0x92, 36 + 3, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().trk[3].mute == 0);
  run(e, tr, 1, {{0, 0x93, 36 + 9, 100}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
  CHECK(e.models.front().trk[9].solo == 1);
  { std::this_thread::sleep_for(std::chrono::milliseconds(40)); bool lit = false;
    for (auto& m : h.ledLog()) if (m.first == 0x93 && m.second == 36 + 9) lit = true;
    CHECK(lit); }   // solo mode: the soloed pad is lit on channel 4
  run(e, tr, 1, {{0, 0xB0, 7, 100}});   // stopped: zone 6 right away
  CHECK(e.curPattern == 6);
  // the scaletta: pattern and bank exactly on a bar, in the middle of a 64-step pattern
  {
    std::string before = h.saveState();
    h.command("{\"c\":\"len\",\"p\":0,\"v\":64}"); h.command("{\"c\":\"pattern\",\"v\":0}"); run(e, tr, 1);
    tr.playing = true; tr.ppq = 0;
    auto until = [&](double ppq) { while (tr.ppq < ppq) run(e, tr, 1); };
    // where a change happened, in 16ths
    auto when = [&](std::function<bool()> f) { for (int i = 0; i < 20000 && !f(); i++) run(e, tr, 1); return tr.ppq * 4; };
    until(6);                                       // bar 2, beat 3: step 24 of 64
    e.setChangeAt(32); run(e, tr, 1, {{0, 0xC0, 4, 0}});
    CHECK(e.curPattern == 0 && e.queuedPattern == 4);
    double w = when([&] { return e.curPattern == 4; });
    CHECK(w >= 32 && w < 32.2 && e.playStep == 0);  // bar 3, from its first step
    // without it: at the end of the loop, as always (pattern 4 has 16 steps: bar 4)
    e.setChangeAt(-1); run(e, tr, 1, {{0, 0xC0, 0, 0}});
    w = when([&] { return e.curPattern == 0; }); CHECK(w >= 47 && w < 47.2);   // (it moves on once the last step is out)
    // an old "when" is not taken for the next change: pattern 0 is 64 long, it ends at 48 + 64
    e.setChangeAt(16); run(e, tr, 1); CHECK(e.changeAt() == -1); run(e, tr, 1, {{0, 0xC0, 3, 0}});
    w = when([&] { return e.curPattern == 3; }); CHECK(w >= 111 && w < 111.2);
    // asked a moment late (2 steps after): in at once, in its place
    e.setChangeAt(128); until(130.5 / 4); run(e, tr, 1, {{0, 0xC0, 0, 0}});
    w = when([&] { return e.curPattern == 0; }); CHECK(w >= 130 && w < 131.2 && e.playStep == 3);
    // a bank: in the last 16th before bar 11 (160), with pattern 0 at step 32 of 64
    { Sample q; q.sr = 44100; q.L.assign(700, 0.2f); auto wv = writeWavFloat(q);
      CHECK(h.importBankFile("Bar", "01_Kick_1.wav", std::string(wv.begin(), wv.end())).find("true") != std::string::npos); }
    int k0 = h.bankIndex(), other = -1;
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));   // the list of the banks is cached for a second
    { auto bn = Hub::bankNames(); for (size_t q = 0; q < bn.size(); q++) if (bn[q] == "Bar") other = (int)q; }
    CHECK(other > 0 && other != k0);
    run(e, tr, 1);                                  // (audio running, or it goes in at once)
    h.requestBank(other, 160);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    until(158.6 / 4); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
    CHECK(h.bankIndex() == k0);
    until(159.3 / 4); std::this_thread::sleep_for(std::chrono::milliseconds(40));
    CHECK(h.bankIndex() == other);
    run(e, tr, 1); CHECK(e.sampleFrames[0] == 700);
    tr.playing = false; run(e, tr, 1);
    CHECK(h.loadState(before)); run(e, tr, 1);
  }
  // patterns: new ones, with a name, copied; names in the "Pattern" parameter; only the last goes away
  {
    auto ok = [&](const std::string& c) { return h.command(c).find("\"ok\":true") != std::string::npos; };
    auto& F = e.models;
    h.command("{\"c\":\"pattern\",\"v\":2}"); run(e, tr, 1);
    int n2 = 0; for (auto& r : F.front().pat[2].tr) for (auto& g : r) n2 += g.on;
    CHECK(n2 > 0 && F.front().npat == 8);
    CHECK(!ok("{\"c\":\"patDel\",\"p\":7}"));                       // the first 8 stay
    CHECK(!ok("{\"c\":\"toggle\",\"p\":8,\"t\":0,\"s\":0}"));       // P9 is not there yet
    CHECK(ok("{\"c\":\"patNew\",\"v\":\"Strofa\",\"from\":2}")); run(e, tr, 1);
    CHECK(F.front().npat == 9 && e.curPattern == 8 && std::string(F.front().pat[8].name) == "Strofa");
    { int n = 0; for (auto& r : F.front().pat[8].tr) for (auto& g : r) n += g.on; CHECK(n == n2); }
    CHECK(ok("{\"c\":\"patNew\",\"v\":\"Perch\xC3\xA9 no\",\"from\":-1}")); run(e, tr, 1);
    CHECK(F.front().npat == 10 && e.curPattern == 9);
    { int n = 0; for (auto& r : F.front().pat[9].tr) for (auto& g : r) n += g.on; CHECK(n == 0); }
    CHECK(ok("{\"c\":\"patName\",\"p\":0,\"v\":\"Intro\"}"));
    auto names = Hub::patternNames(h.instance());
    CHECK(names.size() == 10 && names[0] == "P1 \xC2\xB7 Intro" && names[1] == "P2" && names[8] == "P9 \xC2\xB7 Strofa" &&
          names[9] == "P10 \xC2\xB7 Perch\xC3\xA9 no");
    CHECK(Hub::patternNames(99).empty());
    // the page gets the steps of the pattern in use only; ?full=1 all of them
    CHECK(ok("{\"c\":\"toggle\",\"p\":9,\"t\":3,\"s\":7}")); run(e, tr, 1);
    std::string st = h.stateJson(), full = h.stateJson(true);
    auto count = [](const std::string& a, const std::string& b) { int n = 0; for (size_t p = 0; (p = a.find(b, p)) != std::string::npos; p++) n++; return n; };
    CHECK(count(st, "\"trigs\":") == 1 && count(full, "\"trigs\":") == 10 && st.find("[3,7,100,0,[]]") != std::string::npos);
    // Program Change to P9, to one that is not there (ignored)
    run(e, tr, 1, {{0, 0xC0, 8, 0}}); CHECK(e.curPattern == 8);
    run(e, tr, 1, {{0, 0xC0, 50, 0}}); CHECK(e.curPattern == 8);
    // paste and Svuota keep the name
    h.command("{\"c\":\"copy\",\"p\":9}"); CHECK(ok("{\"c\":\"paste\",\"p\":8}")); run(e, tr, 1);
    CHECK(std::string(F.front().pat[8].name) == "Strofa" && F.front().pat[8].tr[3][7].on == 1);
    h.command("{\"c\":\"clearPat\",\"p\":8}"); run(e, tr, 1);
    CHECK(std::string(F.front().pat[8].name) == "Strofa" && F.front().pat[8].tr[3][7].on == 0);
    h.command("{\"c\":\"undo\"}"); run(e, tr, 1);
    CHECK(F.front().pat[8].tr[3][7].on == 1);
    // delete: only the last; while it plays it moves off it; undo brings it back
    CHECK(!ok("{\"c\":\"patDel\",\"p\":8}"));
    h.command("{\"c\":\"pattern\",\"v\":9}"); run(e, tr, 1);
    tr.playing = true; tr.ppq = 0; run(e, tr, 4);
    CHECK(ok("{\"c\":\"patDel\",\"p\":9}")); run(e, tr, 1);
    CHECK(F.front().npat == 9 && e.curPattern == 8);
    h.command("{\"c\":\"undo\"}"); run(e, tr, 1);
    CHECK(F.front().npat == 10 && F.front().pat[9].tr[3][7].on == 1 && std::string(F.front().pat[9].name) == "Perch\xC3\xA9 no");
    // new while playing: waits for the end of the loop
    CHECK(ok("{\"c\":\"patNew\",\"v\":\"Coda\"}")); run(e, tr, 1);
    CHECK(e.curPattern == 8 && e.queuedPattern == 10);
    for (int i = 0; i < 800 && e.curPattern != 10; i++) run(e, tr, 1);
    CHECK(e.curPattern == 10);
    tr.playing = false; run(e, tr, 1);
    // saved and loaded with the project; an old project (8 patterns) after it goes back to 8
    std::string sv = h.saveState();
    std::string old = sv; { size_t a = old.find("\"pats\":["); old = old.substr(0, a) + "\"pats\":[{\"len\":32,\"trigs\":[[0,0,100,0,[]]]},{\"len\":16,\"trigs\":[]}]}"; }
    CHECK(h.loadState(old)); run(e, tr, 1);
    CHECK(F.front().npat == 8 && F.front().pat[0].len == 32 && e.curPattern == 0 && Hub::patternNames(h.instance())[0] == "P1");
    { int n = 0; for (int p = 1; p < 8; p++) for (auto& r : F.front().pat[p].tr) for (auto& g : r) n += g.on; CHECK(n == 0); }
    CHECK(h.loadState(sv)); run(e, tr, 1);
    CHECK(F.front().npat == 11 && std::string(F.front().pat[10].name) == "Coda" && F.front().pat[9].tr[3][7].on == 1);
    CHECK(h.saveState() == sv || h.saveState().size() == sv.size());
    // up to 128, a long name is cut on a whole character, and it stays quick
    for (int i = 11; i < 128; i++) h.command("{\"c\":\"patNew\",\"v\":\"Pezzo " + std::to_string(i) + "\",\"from\":0}");
    run(e, tr, 1);
    CHECK(F.front().npat == 128 && !ok("{\"c\":\"patNew\"}"));
    run(e, tr, 1, {{0, 0xC0, 127, 0}}); CHECK(e.curPattern == 127);
    h.command("{\"c\":\"patName\",\"p\":127,\"v\":\"\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\xC3\xA0\"}"); run(e, tr, 1);
    CHECK(std::string(F.front().pat[127].name).size() == 30);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; i++) h.command("{\"c\":\"param\",\"t\":1,\"k\":0,\"v\":" + std::to_string(i % 20) + "}");
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 100;
    std::printf("128 patterns: an edit takes %.2f ms, the page's state %zu bytes, the saved one %zu\n", ms, h.stateJson().size(), h.saveState().size());
    CHECK(ms < 20);
    CHECK(h.loadState(saved)); run(e, tr, 1);
    CHECK(F.front().npat == 8);
  }
  // banks: import files of a kit, auto-map them, load the bank, save a new one, library
  {
    auto wavOf = [](int n, float v) { Sample q; q.sr = 44100; q.L.assign(n, v); auto w = writeWavFloat(q); return std::string(w.begin(), w.end()); };
    const char* names[] = {"00_DEMO_Loop_122bpm", "01_Kick_1_A1", "01_Kick_2_G1", "02_Snare_1", "03_Clap_1", "04_HatClosed_1",
                           "05_HatOpen_1", "06_Crash", "07_Tom_Low", "07_Tom_High", "08_NoiseRiser"};
    int i = 0;
    for (const char* n : names) CHECK(h.importBankFile("Prova Kit", std::string(n) + ".wav", wavOf(1000 + 100 * i++, 0.3f)).find("true") != std::string::npos);
    CHECK(h.command("{\"c\":\"bank\",\"name\":\"Prova Kit\"}").find("true") != std::string::npos);
    run(e, tr, 1);
    CHECK(e.sampleFrames[0] == 1100);    // kick 1 on track 1
    CHECK(e.sampleFrames[1] == 1300);    // snare on 2
    CHECK(e.sampleFrames[3] == 1500);    // closed hat on 4
    CHECK(e.sampleFrames[4] == 1600);    // open hat on 5
    CHECK(e.sampleFrames[10] == 1700);   // crash on 11
    CHECK(e.sampleFrames[5] == 1800);    // low tom on 6
    CHECK(e.sampleFrames[15] == 2000);   // riser on 16
    CHECK(std::string(e.models.front().trk[0].name) == "KICK 1 A1");
    CHECK(h.banksJson().find("Prova Kit") != std::string::npos && h.stateJson().find("\"bank\":\"Prova Kit\"") != std::string::npos);
    // save as a new bank, then the internal one, then back
    h.command("{\"c\":\"param\",\"t\":0,\"k\":0,\"v\":5}");
    CHECK(h.command("{\"c\":\"saveBank\",\"name\":\"Mia\"}").find("true") != std::string::npos);
    CHECK(h.command("{\"c\":\"saveBank\",\"name\":\"Mia\"}").find("exists") != std::string::npos);
    CHECK(h.command("{\"c\":\"bank\",\"name\":\"Interna\"}").find("true") != std::string::npos);
    run(e, tr, 1);
    CHECK(e.sampleFrames[0] == builtinSample(0)->frames() && e.models.front().trk[0].p[P_TUNE] == 0);
    CHECK(h.command("{\"c\":\"bank\",\"name\":\"Mia\"}").find("true") != std::string::npos);
    run(e, tr, 1);
    CHECK(e.sampleFrames[0] == 1100 && e.models.front().trk[0].p[P_TUNE] == 5);
    CHECK(e.sampleFrames[11] == builtinSample(11)->frames());   // the internal zap (no file in the kit) was saved too
    // library: every WAV, loadable on a track; nothing outside the folder
    std::string lib = h.libraryJson();
    CHECK(lib.find("banche/Prova Kit/02_Snare_1.wav") != std::string::npos);
    CHECK(h.command("{\"c\":\"libLoad\",\"t\":2,\"path\":\"banche/Prova Kit/02_Snare_1.wav\"}").find("true") != std::string::npos);
    run(e, tr, 1);
    CHECK(e.sampleFrames[2] == 1300);
    CHECK(h.command("{\"c\":\"libLoad\",\"t\":2,\"path\":\"../../etc/passwd.wav\"}").find("false") != std::string::npos);

    // "Banca" from the host (the GL-8 bridge in REAPER): by index, 0 = Interna, then A..Z
    auto banks = Hub::bankNames();
    int iMia = -1, iProva = -1;
    for (size_t k = 0; k < banks.size(); k++) { if (banks[k] == "Mia") iMia = (int)k; if (banks[k] == "Prova Kit") iProva = (int)k; }
    CHECK(banks.size() >= 3 && banks[0] == "Interna" && iMia > 0 && iProva > iMia);
    CHECK(h.bankIndex() == iMia);
    auto waitPump = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); };
    // stopped: right away
    uint32_t seq0 = h.bankSeq();
    tr.playing = false; run(e, tr, 1);
    h.requestBank(0); waitPump(); run(e, tr, 1); waitPump(); run(e, tr, 1);
    CHECK(e.sampleFrames[0] == builtinSample(0)->frames() && h.bankIndex() == 0 && h.bankSeq() != seq0);
    // playing: loaded ahead, in on the last step of the loop (before the loop starts again)
    h.command("{\"c\":\"pattern\",\"v\":0}"); run(e, tr, 1);
    CHECK(e.models.front().pat[0].len == 16);
    tr.playing = true; tr.ppq = 0; run(e, tr, 1);
    while (tr.ppq < 0.5) run(e, tr, 1);
    h.requestBank(iProva); waitPump(); run(e, tr, 1);
    CHECK(h.stateJson().find("\"bankNext\":\"Prova Kit\"") != std::string::npos);
    while (tr.ppq < 3.6) run(e, tr, 1);
    waitPump(); run(e, tr, 1);
    CHECK(e.sampleFrames[0] == builtinSample(0)->frames() && h.bankIndex() == 0);   // not yet: the loop goes on with the old one
    while (tr.ppq < 3.78) run(e, tr, 1);   // the last step (3.75) has started
    waitPump(); run(e, tr, 1);
    CHECK(tr.ppq < 4.0);
    CHECK(e.sampleFrames[0] == 1100 && h.bankIndex() == iProva);   // in before the loop starts again
    CHECK(std::string(e.models.front().trk[0].name) == "KICK 1 A1");
    CHECK(h.stateJson().find("bankNext") == std::string::npos);
    // the same one again: nothing; an index past the list: nothing
    seq0 = h.bankSeq();
    h.requestBank(iProva); h.requestBank(999); waitPump(); run(e, tr, 1);
    CHECK(h.bankSeq() == seq0);
    // two requests before the end of the loop: the last one wins
    while (tr.ppq < 4.5) run(e, tr, 1);
    h.requestBank(0); waitPump(); h.requestBank(iMia); waitPump(); run(e, tr, 1);
    while (tr.ppq < 7.85) run(e, tr, 1);
    waitPump(); run(e, tr, 1);
    CHECK(h.bankIndex() == iMia && e.sampleFrames[0] == 1100 && e.models.front().trk[0].p[P_TUNE] == 5);
    // the stop with a bank waiting: it goes in right away
    h.requestBank(iProva); waitPump(); run(e, tr, 1);
    tr.playing = false; run(e, tr, 1); waitPump(); run(e, tr, 1);
    CHECK(h.bankIndex() == iProva && e.models.front().trk[0].p[P_TUNE] == 0);
    // the bank in use is saved with the project
    std::string st = h.saveState();
    CHECK(st.find("\"bank\":\"Prova Kit\"") != std::string::npos);
    h.command("{\"c\":\"bank\",\"name\":\"Interna\"}");
    CHECK(h.bankIndex() == 0);
    CHECK(h.loadState(st) && h.bankIndex() == iProva);
    tr.ppq = 0;
  }
  // choke group: closed hat (track 4) cuts the open hat (track 5); round-robin; saturation param
  {
    h.command("{\"c\":\"bank\",\"name\":\"Interna\"}");
    for (int t = 0; t < NT; t++) { h.command("{\"c\":\"mute\",\"t\":" + std::to_string(t) + ",\"v\":0}"); h.command("{\"c\":\"solo\",\"t\":" + std::to_string(t) + ",\"v\":0}"); }
    run(e, tr, 4);
    auto tailEnergy = [&](bool choke) {
      h.command(std::string("{\"c\":\"choke\",\"t\":3,\"v\":") + (choke ? "1" : "0") + "}");
      h.command(std::string("{\"c\":\"choke\",\"t\":4,\"v\":") + (choke ? "1" : "0") + "}");
      run(e, tr, 200);   // silence
      std::vector<float> L(256), R(256); std::vector<MidiOut> mo; double en = 0;
      h.command("{\"c\":\"hit\",\"t\":4}");
      for (int b = 0; b < 140; b++) {   // 0.75 s
        if (b == 20) h.command("{\"c\":\"hit\",\"t\":3}");
        e.process(tr, nullptr, 0, nullptr, nullptr, L.data(), R.data(), 256, &mo);
        if (b > 80) for (float x : L) en += x * x;   // after the closed hat has ended
      }
      return en;
    };
    double open = tailEnergy(false), cut = tailEnergy(true);
    std::printf("open hat tail: %.5f without choke, %.7f with\n", open, cut);
    CHECK(open > 0.01 && cut < open * 0.01);
    CHECK(h.command("{\"c\":\"rrAdd\",\"t\":0,\"path\":\"banche/Prova Kit/01_Kick_2_G1.wav\"}").find("true") != std::string::npos);
    CHECK(h.command("{\"c\":\"rrAdd\",\"t\":0,\"path\":\"banche/Prova Kit/02_Snare_1.wav\"}").find("true") != std::string::npos);
    CHECK(h.command("{\"c\":\"rrAdd\",\"t\":0,\"path\":\"../x.wav\"}").find("false") != std::string::npos);
    std::string st = h.stateJson();
    CHECK(st.find("\"rrMode\":1,\"rr\":[{\"i\":0,\"name\":\"01_Kick_2_G1\"},{\"i\":1,\"name\":\"02_Snare_1\"}]") != std::string::npos);
    for (int i = 0; i < 6; i++) { h.command("{\"c\":\"hit\",\"t\":0}"); run(e, tr, 3); }
    std::string saved = h.saveState();
    CHECK(saved.find("01_Kick_2_G1.wav") != std::string::npos);
    h.command("{\"c\":\"rrClear\",\"t\":0}");
    CHECK(h.stateJson().find("\"rr\":[{") == std::string::npos);
    CHECK(h.loadState(saved)); run(e, tr, 1);
    CHECK(h.stateJson().find("02_Snare_1\"}]") != std::string::npos);
    CHECK(h.command("{\"c\":\"lock\",\"p\":0,\"t\":0,\"s\":0,\"k\":16,\"v\":90}").find("true") != std::string::npos);
    run(e, tr, 1);
    CHECK(e.models.front().pat[0].tr[0][0].locked(P_DRIVE) && e.models.front().pat[0].tr[0][0].lock[P_DRIVE] == 90);
    run(e, tr, 1, {{0, 0xB0, 36, 127}}); std::this_thread::sleep_for(std::chrono::milliseconds(40)); run(e, tr, 1);
    CHECK(e.models.front().trk[e.models.front().selT].p[P_DRIVE] == 127);   // CC 36 = saturation
  }
  // ---------------- sampler: transients, chop on pads, edits, preview, threshold recording
  {
    Sample src; src.sr = 48000; src.L.assign(48000, 0.f);
    uint32_t rs = 777;
    for (int hit = 0; hit < 4; hit++)
      for (int i = 0; i < 6000; i++) {
        rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
        src.L[hit * 12000 + 200 + i] = (float)(((rs & 0xFFFF) / 32768.0 - 1.0) * 0.6 * std::exp(-i / 900.0));
      }
    auto wav = writeWavFloat(src);
    CHECK(h.loadSampleWav(3, "Break", std::string((const char*)wav.data(), wav.size())).find("true") != std::string::npos);
    run(e, tr, 2);
    std::string tj = h.transientsJson(3, 50);
    std::printf("transients %s\n", tj.c_str());
    J tp; CHECK(parseJson(tj, tp));
    CHECK(tp["pts"].size() == 4);
    for (int k = 1; k < 4 && k < (int)tp["pts"].size(); k++) CHECK(std::abs(tp["pts"][k].i() - (k * 12000 + 200)) < 200);
    // chop the 4 hits onto tracks 9..12, choke group 2
    CHECK(h.command("{\"c\":\"chop\",\"t\":3,\"pts\":[0,12000,24000,36000],\"dest\":8,\"choke\":2}").find("true") != std::string::npos);
    run(e, tr, 2);
    std::string sj = h.stateJson();
    J sp; CHECK(parseJson(sj, sp));
    for (int k = 8; k < 12; k++) {
      CHECK(sp["tracks"][k]["frames"].i() == 12000);
      CHECK(sp["tracks"][k]["choke"].i() == 2);
    }
    CHECK(sp["tracks"][8]["name"].str() == "BREAK 01");
    CHECK(sp["tracks"][11]["sample"].str() == "Break 04");
    // edits on track 9: normalize, trim, undo, undo
    CHECK(h.command("{\"c\":\"edit\",\"t\":8,\"op\":\"normalize\"}").find("true") != std::string::npos);
    run(e, tr, 2);
    { const Sample* x = e.sampleOf(8); float pk = 0; for (float v : x->L) pk = std::max(pk, std::fabs(v)); CHECK(std::fabs(pk - 0.966f) < 0.01f); }
    CHECK(h.command("{\"c\":\"edit\",\"t\":8,\"op\":\"trim\",\"a\":100,\"b\":2100}").find("true") != std::string::npos);
    run(e, tr, 2);
    CHECK(e.sampleOf(8)->frames() == 2000);
    CHECK(h.command("{\"c\":\"sampUndo\",\"t\":8}").find("true") != std::string::npos);
    run(e, tr, 2);
    CHECK(e.sampleOf(8)->frames() == 12000);
    { const Sample* x = e.sampleOf(8); float pk = 0; for (float v : x->L) pk = std::max(pk, std::fabs(v)); CHECK(std::fabs(pk - 0.966f) < 0.01f); }
    CHECK(h.command("{\"c\":\"sampUndo\",\"t\":8}").find("true") != std::string::npos);
    CHECK(h.command("{\"c\":\"sampUndo\",\"t\":8}").find("true") != std::string::npos);   // back to the built-in
    CHECK(h.command("{\"c\":\"sampUndo\",\"t\":8}").find("false") != std::string::npos);
    run(e, tr, 2);
    CHECK(e.sampleOf(8) == builtinSample(8));
    // preview of frames 200..700 of track 12 (slice 04): sound only there
    tr.playing = false; h.command("{\"c\":\"iplay\",\"v\":0}");
    run(e, tr, 400);
    h.command("{\"c\":\"hit\",\"t\":11,\"a\":200,\"b\":700}");
    {
      std::vector<float> L(1024), R(1024); std::vector<MidiOut> mo;
      e.process(tr, nullptr, 0, nullptr, nullptr, L.data(), R.data(), 1024, &mo);
      float early = 0, late = 0;
      for (int i = 0; i < 500; i++) early = std::max(early, std::fabs(L[i]));
      for (int i = 520; i < 1024; i++) late = std::max(late, std::fabs(L[i]));
      std::printf("preview early %.3f late %.5f\n", early, late);
      CHECK(early > 0.1f && late < 1e-4f);
    }
    // threshold recording from the side-chain input onto track 13: waits for the sound, keeps 10 ms before
    CHECK(h.command("{\"c\":\"recStart\",\"v\":1,\"t\":12,\"thr\":-20,\"sec\":2}").find("true") != std::string::npos);
    {
      std::vector<float> L(256), R(256), in(256, 0.f); std::vector<MidiOut> mo;
      for (int b = 0; b < 12; b++) {
        if (b == 3) for (int i = 100; i < 256; i++) in[i] = 0.5f;
        if (b == 0) for (int i = 0; i < 256; i++) in[i] = 0.01f * (i & 1);   // noise under the threshold
        else if (b < 3) std::fill(in.begin(), in.end(), 0.f);
        e.process(tr, nullptr, 0, in.data(), in.data(), L.data(), R.data(), 256, &mo);
        if (b == 1) CHECK(e.recArmed.load() && e.recFrames.load() == 0);
      }
      CHECK(!e.recArmed.load());
      h.command("{\"c\":\"recStop\"}");
      e.process(tr, nullptr, 0, in.data(), in.data(), L.data(), R.data(), 256, &mo);
      std::this_thread::sleep_for(std::chrono::milliseconds(80));
      run(e, tr, 2);
      const Sample* x = e.sampleOf(12);
      std::printf("rec frames %d\n", x->frames());
      CHECK(x->frames() == 480 + 156 + 8 * 256);
      CHECK(x->L[480] == 0.5f && x->L[479] == 0.f);
    }
    CHECK(h.pollJson().find("\"inPk\":") != std::string::npos);
  }
  std::printf("poll %s\n", h.pollJson().c_str());

  // two PASSO-16 (two tracks): one server, each its own page and API (/1/, /2/; "/" = the first)
  {
    auto ep2 = std::make_unique<Engine>(); ep2->prepare(48000, 256);
    auto hp2 = std::make_unique<Hub>(*ep2); Hub& h2 = *hp2; h2.setSampleRate(48000);
    CHECK(h2.start(18092) && h2.port() == h.port());
    CHECK(h.instance() == 1 && h2.instance() == 2);
    h.setTrackName("Drum PASSO"); h2.setTrackName("Percussioni");
    httplib::Client cli("127.0.0.1", h.port());
    auto get = [&](const std::string& p) { auto r = cli.Get(p.c_str()); return r ? std::to_string(r->status) + " " + r->body : std::string("none"); };
    CHECK(get("/api/state").find("\"inst\":1") != std::string::npos);
    CHECK(get("/1/api/state").find("\"track\":\"Drum PASSO\"") != std::string::npos);
    CHECK(get("/2/api/state").find("\"inst\":2") != std::string::npos && get("/2/api/state").find("Percussioni") != std::string::npos);
    CHECK(get("/3/api/state").rfind("404", 0) == 0);
    CHECK(get("/2/").rfind("200", 0) == 0 && get("/2").rfind("200", 0) == 0 && get("/").rfind("200", 0) == 0);
    CHECK(get("/7/").rfind("404", 0) == 0);
    std::string list = get("/api/instances");
    CHECK(list.find("{\"n\":1,\"track\":\"Drum PASSO\"}") != std::string::npos && list.find("{\"n\":2,\"track\":\"Percussioni\"}") != std::string::npos);
    // a command on /2 changes only the second one
    int before1 = e.models.front().pat[0].tr[9][9].on;
    auto r = cli.Post("/2/api/cmd", "{\"c\":\"toggle\",\"p\":0,\"t\":9,\"s\":9}", "application/json");
    CHECK(r && r->body.find("true") != std::string::npos);
    Transport tr2; tr2.sampleRate = 48000; tr2.tempo = 120; tr2.ppqValid = true;
    run(*ep2, tr2, 1); run(e, tr, 1);
    CHECK(ep2->models.front().pat[0].tr[9][9].on != 0 && e.models.front().pat[0].tr[9][9].on == before1);
    // the second goes away: /2 is gone, the first still answers; a new one takes the free number 2
    h2.stop();
    CHECK(get("/2/api/state").rfind("404", 0) == 0 && get("/1/api/state").rfind("200", 0) == 0);
    auto ep3 = std::make_unique<Engine>(); ep3->prepare(48000, 256);
    auto hp3 = std::make_unique<Hub>(*ep3);
    CHECK(hp3->start(18092) && hp3->instance() == 2);
    hp3->stop();
  }
  // folders of patterns: Liveset and Festa, on two PASSO-16 together
  {
    auto ep2 = std::make_unique<Engine>(); Engine& e2 = *ep2; e2.prepare(48000, 256);
    auto hp2 = std::make_unique<Hub>(e2); Hub& h2 = *hp2; h2.setSampleRate(48000); h2.start(18092);
    Transport t2; t2.sampleRate = 48000; t2.tempo = 120; t2.ppqValid = true;
    auto cmd = [&](Hub& x, const std::string& c) { bool ok = x.command(c).find("\"ok\":true") != std::string::npos; run(e, tr, 2); run(e2, t2, 2); return ok; };
    auto on = [&](Engine& x, int p, int t, int s) { return x.models.front().pat[p].tr[t][s].on != 0; };
    auto has = [&](Hub& x, const char* what) { return x.stateJson().find(what) != std::string::npos; };
    tr.playing = false; run(e, tr, 1);
    CHECK(h.folder() == "Principale" && !h.patLocked());
    CHECK(cmd(h, "{\"c\":\"folderName\",\"name\":\"Liveset \\\"26\\\" \xC3\xA8\"}"));
    CHECK(h.folder() == "Liveset \"26\" \xC3\xA8" && h2.folder() == h.folder());
    // the liveset: a step with a p-lock, a tenth pattern with a name, a long one, a sound of its own, a level
    cmd(h, "{\"c\":\"clearPat\",\"p\":0}"); cmd(h, "{\"c\":\"toggle\",\"p\":0,\"t\":2,\"s\":7}"); cmd(h, "{\"c\":\"lock\",\"p\":0,\"t\":2,\"s\":7,\"k\":0,\"v\":5}");
    while (e.models.front().npat < 10) CHECK(cmd(h, "{\"c\":\"patNew\",\"v\":\"Strofa\"}"));
    cmd(h, "{\"c\":\"len\",\"p\":9,\"v\":64}"); cmd(h, "{\"c\":\"toggle\",\"p\":9,\"t\":0,\"s\":63}"); cmd(h, "{\"c\":\"patName\",\"p\":9,\"v\":\"Coda\"}");
    Sample sm; sm.sr = 44100; sm.L.assign(1234, 0.3f); auto w = writeWavFloat(sm);
    h.loadSampleWav(3, "mio", std::string(w.begin(), w.end())); cmd(h, "{\"c\":\"param\",\"t\":3,\"k\":6,\"v\":77}");
    cmd(h2, "{\"c\":\"toggle\",\"p\":1,\"t\":5,\"s\":5}"); cmd(h2, "{\"c\":\"pattern\",\"v\":1}");
    cmd(h, "{\"c\":\"pattern\",\"v\":9}"); CHECK(e.curPattern == 9 && e2.curPattern == 1);
    // every pattern with every step, as text
    auto pats = [](Hub& x) { std::string a = x.stateJson(true); size_t i = a.find("\"pats\":["); return a.substr(i, a.find("\"params\":[") - i); };
    const std::string pats1 = pats(h), pats2 = pats(h2);
    CHECK(pats1.size() > 300 && pats1.find("Coda") != std::string::npos);
    // a new folder: everywhere, empty, same sounds
    CHECK(cmd(h, "{\"c\":\"folderNew\",\"name\":\"Festa\"}"));
    CHECK(h.folder() == "Festa" && h2.folder() == "Festa" && e.curPattern == 0 && e2.curPattern == 0);
    CHECK(e.models.front().npat == 8 && !on(e, 0, 2, 7) && !on(e2, 1, 5, 5) && e.sampleFrames[3] == 1234);
    CHECK(!cmd(h, "{\"c\":\"folderNew\",\"name\":\"Festa\"}") && !cmd(h, "{\"c\":\"folderNew\",\"name\":\"  \"}") && !cmd(h, "{\"c\":\"folder\",\"name\":\"boh\"}"));
    cmd(h, "{\"c\":\"undo\"}"); CHECK(!on(e, 0, 2, 7));       // Ctrl+Z does not bring the other folder's back
    // the party: they touch everything
    cmd(h, "{\"c\":\"toggle\",\"p\":0,\"t\":0,\"s\":0}"); cmd(h, "{\"c\":\"builtin\",\"t\":3}"); cmd(h, "{\"c\":\"param\",\"t\":3,\"k\":6,\"v\":1}"); cmd(h, "{\"c\":\"mute\",\"t\":0,\"v\":1}");
    cmd(h2, "{\"c\":\"euclid\",\"p\":1,\"t\":5,\"k\":16,\"r\":0}");
    CHECK(e.sampleFrames[3] != 1234);
    // saved like this, opened again: both folders are there
    const std::string saved = h.saveState();
    CHECK(h.loadState(saved)); run(e, tr, 2);
    CHECK(h.folder() == "Festa" && on(e, 0, 0, 0) && has(h, "\"folders\":[{\"name\":\"Liveset \\\"26\\\" \xC3\xA8\",\"lock\":0},{\"name\":\"Festa\",\"lock\":0}]"));
    // back to the liveset (asked on the second one): as it was, sounds too, on the pattern of then
    CHECK(cmd(h2, "{\"c\":\"folder\",\"name\":\"Liveset \\\"26\\\" \xC3\xA8\"}"));
    CHECK(h.folder() != "Festa" && e.curPattern == 9 && e2.curPattern == 1);
    CHECK(pats(h) == pats1 && pats(h2) == pats2);
    CHECK(e.sampleFrames[3] == 1234 && e.models.front().trk[3].p[6] == 77 && !e.models.front().trk[0].mute);
    CHECK(e.models.front().pat[0].tr[2][7].locked(0) && e.models.front().pat[9].len == 64 && Hub::patternNames(1).back() == "P10 \xC2\xB7 Coda");
    // locked: it plays, it does not change
    CHECK(cmd(h, "{\"c\":\"folderLock\",\"v\":1}") && h.patLocked() && h2.patLocked());
    for (const char* c : {"{\"c\":\"toggle\",\"p\":0,\"t\":2,\"s\":7}", "{\"c\":\"clearPat\",\"p\":0}", "{\"c\":\"undo\"}", "{\"c\":\"patDel\",\"p\":9}", "{\"c\":\"len\",\"p\":0,\"v\":32}",
                          "{\"c\":\"rec\",\"v\":1}", "{\"c\":\"demo\"}", "{\"c\":\"folderDel\"}", "{\"c\":\"lock\",\"p\":0,\"t\":1,\"s\":1,\"k\":0,\"v\":1}"})
      CHECK(!cmd(h, c));
    CHECK(pats(h) == pats1);
    CHECK(cmd(h, "{\"c\":\"pattern\",\"v\":2}") && e.curPattern == 2 && cmd(h, "{\"c\":\"mute\",\"t\":1,\"v\":1}") && cmd(h, "{\"c\":\"mute\",\"t\":1,\"v\":0}"));
    CHECK(cmd(h, "{\"c\":\"copy\",\"p\":0}"));                   // copied from here into the other folder
    // the Launchpad: a step in a locked folder = red, nothing changes
    {
      Launchpad& lp = Launchpad::get(); CHECK(lp.status().find("non trovato") != std::string::npos); Launchpad::fakeDevice(true);
      for (int i = 0; i < 300 && lp.status() != "Launchpad collegato"; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      auto nap = [&](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); run(e, tr, 1); };
      nap(100); lp.fakePress(83, true); lp.fakePress(83, false); nap(100);
      auto c = lp.led(83); CHECK(lp.selected() == 1 && c.r == 127 && c.g == 0 && !on(e, 2, 0, 2));
      cmd(h, "{\"c\":\"folder\",\"name\":\"Festa\"}"); CHECK(!h.patLocked()); nap(400);
      const bool b0 = on(e, 0, 0, 2); lp.fakePress(83, true); lp.fakePress(83, false); nap(150); run(e, tr, 1); CHECK(on(e, 0, 0, 2) != b0);
      Launchpad::fakeDevice(false);
    }
    CHECK(cmd(h, "{\"c\":\"paste\",\"p\":4}") && on(e, 4, 2, 7));
    // while it plays: the other folder comes in at once
    tr.playing = true; tr.ppq = 0; run(e, tr, 20); CHECK(e.playStep >= 0);
    cmd(h, "{\"c\":\"folder\",\"name\":\"Liveset \\\"26\\\" \xC3\xA8\"}"); CHECK(e.curPattern == 2 && e.queuedPattern == -1); run(e, tr, 200);
    cmd(h, "{\"c\":\"pattern\",\"v\":0}"); CHECK(e.curPattern == 2 && e.queuedPattern == 0);   // a pattern still waits for the end of the loop
    tr.playing = false; run(e, tr, 2);
    // a PASSO-16 added later does not have the folder: it makes it
    { auto ep3 = std::make_unique<Engine>(); ep3->prepare(48000, 256); auto hp3 = std::make_unique<Hub>(*ep3); hp3->start(18092);
      CHECK(cmd(h, "{\"c\":\"folder\",\"name\":\"Festa\"}") && hp3->folder() == "Festa"); hp3->stop(); }
    // away with it: back to the other one
    CHECK(cmd(h, "{\"c\":\"folderDel\"}") && h.folder() != "Festa" && h2.folder() == h.folder() && !has(h, "Festa") && !has(h2, "Festa"));
    CHECK(!cmd(h, "{\"c\":\"folderDel\"}"));
    CHECK(cmd(h, "{\"c\":\"folderLock\",\"v\":0}") && cmd(h, "{\"c\":\"toggle\",\"p\":0,\"t\":2,\"s\":7}") && !on(e, 0, 2, 7));
    // a project from before the folders
    { std::string old = h.saveState(); old = old.substr(0, old.find(",\"folders\":[")) + "}"; CHECK(h.loadState(old) && h.folder() == "Principale" && !h.patLocked()); }
    h2.stop();
  }
  // Launchpad Mini MK3 (a pretend one): 8 sounds x 8 steps, arrows, Session, Drums, Stop/Solo/Mute
  {
    using LP = Launchpad;
    LP& lp = LP::get();
    auto ep2 = std::make_unique<Engine>(); Engine& e2 = *ep2; e2.prepare(48000, 256);
    auto hp2 = std::make_unique<Hub>(e2); Hub& h2 = *hp2; h2.setSampleRate(48000); h2.start(18092);
    Transport t1; t1.sampleRate = 48000; t1.tempo = 120; t1.ppqValid = true;
    Transport t2 = t1;
    h.command("{\"c\":\"instMute\",\"v\":0}");
    for (auto* x : {&h, &h2}) {
      x->command("{\"c\":\"pattern\",\"v\":0}"); x->command("{\"c\":\"clearPat\",\"p\":0}"); x->command("{\"c\":\"len\",\"p\":0,\"v\":32}");
      for (int t = 0; t < 16; t++) { x->command("{\"c\":\"mute\",\"t\":" + std::to_string(t) + ",\"v\":0}"); x->command("{\"c\":\"solo\",\"t\":" + std::to_string(t) + ",\"v\":0}"); }
    }
    // both PASSO-16 run while waiting (as in a DAW), in about real time
    // by the clock, not by counting the sleeps: on Windows a 5 ms sleep can take 15
    auto wait = [&](int ms) {
      const double t0 = Engine::now();
      int blocks = 0;
      for (double el = 0; el < ms / 1000.0; el = Engine::now() - t0) {
        for (; blocks <= el * 48000 / 256; blocks++) { run(e, t1, 1); run(e2, t2, 1); }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      run(e, t1, 1); run(e2, t2, 1);
    };
    auto tap = [&](int b) { lp.fakePress(b, true); lp.fakePress(b, false); wait(60); };
    auto lit = [&](int b) { auto c = lp.led(b); return (int)c.r + c.g + c.b; };
    auto on = [&](Engine& x, int p, int t, int s) { return x.models.front().pat[p].tr[t][s].on != 0; };
    wait(100);
    LP::fakeDevice(true); wait(2300);
    CHECK(lp.status() == "Launchpad collegato" && lp.selected() == 1);
    // pads: the top row is sound 1, 8 steps
    tap(81); CHECK(on(e, 0, 0, 0) && lit(81) > 100);
    tap(88); CHECK(on(e, 0, 0, 7));
    tap(11); CHECK(on(e, 0, 7, 0));
    tap(81); CHECK(!on(e, 0, 0, 0) && lit(81) < 40);
    // pages: 32 steps = 4
    CHECK(lit(LP::LEFT) == 0 && lit(LP::RIGHT) > 0);
    tap(LP::RIGHT); tap(LP::RIGHT); tap(LP::RIGHT); tap(LP::RIGHT);
    CHECK(lit(LP::RIGHT) == 0 && lit(LP::LEFT) > 0);
    tap(82); CHECK(on(e, 0, 0, 25));
    // sounds 9-16
    tap(LP::ARROW2); tap(82); CHECK(on(e, 0, 8, 25)); tap(LP::ARROW1);
    // a shorter pattern: the page comes back to one that exists
    h.command("{\"c\":\"len\",\"p\":0,\"v\":16}"); wait(60);
    tap(81); CHECK(on(e, 0, 0, 8)); tap(LP::LEFT);
    // down / up: the other PASSO-16, in its own colour
    auto c1 = lp.led(88);
    tap(LP::DOWN); CHECK(lp.selected() == 2 && lit(LP::DOWN) == 0 && lit(LP::UP) > 0);
    tap(LP::DOWN); CHECK(lp.selected() == 2);
    tap(88); CHECK(on(e2, 0, 0, 7) && lp.led(88) != c1);
    // Session: left / right = pattern, up / down nothing
    tap(LP::SESSION); CHECK(lit(LP::SESSION) > 300);
    tap(LP::RIGHT); CHECK(e2.curPattern == 1 && e.curPattern == 0);
    tap(LP::DOWN); tap(LP::UP); CHECK(lp.selected() == 2);
    tap(LP::LEFT); tap(LP::LEFT); CHECK(e2.curPattern == 0);
    tap(84); CHECK(e2.curPattern == 3 && !on(e2, 3, 0, 3)); tap(81);       // a pad = that pattern
    // while it plays: at the end of the loop, and quick presses add up
    t2.playing = true; t2.ppq = 0.1; wait(30);
    lp.fakePress(LP::RIGHT, true); lp.fakePress(LP::RIGHT, false); lp.fakePress(LP::RIGHT, true); lp.fakePress(LP::RIGHT, false);
    wait(40); CHECK(e2.curPattern == 0 && e2.queuedPattern == 2);
    t2.ppq = 7.6; wait(300); CHECK(e2.curPattern == 2);
    t2.playing = false; wait(20);
    // Drums: up / down = bank
    tap(LP::DRUMS); CHECK(lit(LP::SESSION) < 40 && lit(LP::DRUMS) > 300);
    const int nb = (int)Hub::bankNames().size();
    CHECK(nb > 2 && h2.bankIndex() == 0);
    tap(LP::DOWN); wait(200); CHECK(h2.bankIndex() == 1);
    tap(LP::LEFT); tap(LP::RIGHT); CHECK(e2.curPattern == 2);
    tap(LP::UP); wait(200); CHECK(h2.bankIndex() == 0);
    tap(LP::UP); wait(100); CHECK(h2.bankIndex() == 0);
    tap(LP::DRUMS); CHECK(lit(LP::DRUMS) < 40);                            // back to the rhythm
    // Stop/Solo/Mute: a press = mute this one, held 1 s = solo
    tap(LP::STOP); CHECK(e2.silent && !e.silent && lp.led(LP::STOP).r == 127);
    // muted: in time, no sound
    h2.command("{\"c\":\"toggle\",\"p\":2,\"t\":0,\"s\":0}"); h2.command("{\"c\":\"toggle\",\"p\":2,\"t\":0,\"s\":4}");
    e2.hits.exchange(0); t2.playing = true; t2.ppq = 0; wait(700); CHECK(e2.hits.exchange(0) == 0 && e2.playStep > 0);
    tap(LP::STOP); CHECK(!e2.silent);
    t2.ppq = 0; wait(100); CHECK(e2.hits.exchange(0) != 0); t2.playing = false; wait(20);
    lp.fakePress(LP::STOP, true); wait(700); CHECK(!e.silent && !e2.silent);
    wait(500); CHECK(e.silent && !e2.silent); lp.fakePress(LP::STOP, false); wait(60);
    CHECK(e.silent && !e2.silent && h.pollJson().find("\"sil\":1") != std::string::npos && h2.pollJson().find("\"is\":1") != std::string::npos);
    tap(LP::UP); CHECK(lp.selected() == 1 && lp.led(LP::STOP).r == 30);
    lp.fakePress(LP::STOP, true); wait(1200); lp.fakePress(LP::STOP, false); wait(60);
    CHECK(!e.silent && e2.silent);                                         // the solo moves here
    tap(LP::STOP); CHECK(!e.silent && !e2.silent);
    // the one it is on goes away while in solo: back to the other, nobody stays silent
    tap(LP::DOWN); lp.fakePress(LP::STOP, true); wait(1200); lp.fakePress(LP::STOP, false); wait(60); CHECK(e.silent);
    h2.stop(); wait(60); CHECK(lp.selected() == 1 && !e.silent);
    LP::fakeDevice(false);
  }
  h.stop();
  std::printf(fails ? "%d FAIL\n" : "hub ok\n", fails);
  std::fflush(stdout);
  return fails ? 1 : 0;
}
