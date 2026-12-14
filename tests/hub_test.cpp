// Hub + engine without HTTP: commands, live rec, BeatStep CC, samples, saved state.
#include <cassert>
#include <memory>
#include <cstdio>
#include <thread>
#include <vector>
#include "../core/hub.h"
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
  }
  std::printf("poll %s\n", h.pollJson().c_str());
  h.stop();
  std::printf(fails ? "%d FAIL\n" : "hub ok\n", fails);
  std::fflush(stdout);
  return fails ? 1 : 0;
}
