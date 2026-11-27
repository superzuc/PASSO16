// A fake host for trying the page: engine + hub, audio blocks in real time, the transport
// playing at 120 BPM if "play" is given. http://127.0.0.1:8092/
#include <chrono>
#include <cstdio>
#include <memory>
#include <cstring>
#include <thread>
#include <vector>
#include "../core/hub.h"
using namespace passo;
int main(int argc, char** argv) {
  int seconds = argc > 1 ? std::atoi(argv[1]) : 30;
  bool play = argc > 2 && !std::strcmp(argv[2], "play");
  auto ep = std::make_unique<Engine>(); Engine& e = *ep; e.prepare(48000, 512);
  auto hp = std::make_unique<Hub>(e); Hub& h = *hp; h.setSampleRate(48000);
  if (!h.start(8092)) { std::printf("no port\n"); return 1; }
  std::printf("http://127.0.0.1:%d/\n", h.port()); std::fflush(stdout);
  Transport tr; tr.sampleRate = 48000; tr.tempo = 120; tr.ppqValid = true; tr.playing = play;
  std::vector<float> L(512), R(512); std::vector<MidiOut> mo;
  auto t0 = std::chrono::steady_clock::now(); long blocks = 0;
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
    e.process(tr, nullptr, 0, nullptr, nullptr, L.data(), R.data(), 512, &mo); mo.clear();
    if (tr.playing) tr.ppq += 512 / 48000.0 * 2;
    blocks++;
    std::this_thread::sleep_until(t0 + std::chrono::microseconds((long long)(blocks * 512 * 1e6 / 48000)));
  }
  h.stop();
  return 0;
}
