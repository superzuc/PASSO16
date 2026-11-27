// Offline render: plays the demo for 4 bars at 120 BPM like a host would, writes render.wav,
// and checks that the steps start on the right samples.
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>
#include "../core/engine.h"
using namespace passo;
int main(int argc, char** argv) {
  const double sr = 48000; const int B = 256;
  auto ep = std::make_unique<Engine>(); Engine& e = *ep; e.prepare(sr, B);
  bool soloKick = argc > 2;
  if (soloKick) for (int i = 0; i < 3; i++) e.models.raw(i).trk[0].solo = 1;
  Transport tr; tr.playing = true; tr.ppqValid = true; tr.tempo = 120; tr.sampleRate = sr;
  int total = (int)(sr * 8);   // 4 bars at 120
  Sample out; out.sr = sr; out.L.resize(total); out.R.resize(total);
  std::vector<float> L(B), R(B);
  std::vector<MidiOut> mo;
  int firstKick = -1; long hitsCount = 0;
  for (int pos = 0; pos < total; pos += B) {
    int n = std::min(B, total - pos);
    tr.ppq = pos / sr * tr.tempo / 60.0;
    uint32_t before = e.hits.exchange(0);
    (void)before;
    e.process(tr, nullptr, 0, nullptr, nullptr, L.data(), R.data(), n, &mo);
    uint32_t h = e.hits.exchange(0);
    if (h) hitsCount++;
    for (int i = 0; i < n; i++) { out.L[pos + i] = L[i]; out.R[pos + i] = R[i]; if (firstKick < 0 && std::fabs(L[i]) > 1e-4) firstKick = pos + i; }
  }
  double rms = 0, peak = 0;
  for (int i = 0; i < total; i++) { rms += out.L[i] * out.L[i]; peak = std::max(peak, (double)std::fabs(out.L[i])); }
  rms = std::sqrt(rms / total);
  // energy at each beat (kick on 0,4,8,12): the first 5 ms after the beat should be loud
  int beatsOk = 0;
  for (int b = 0; b < 16; b++) {
    int at = (int)(b * 0.5 * sr); double s = 0;
    for (int i = at; i < at + 240; i++) s += std::fabs(out.L[i]);
    double pre = 0; for (int i = at - 240; i < at && i >= 0; i++) pre += std::fabs(out.L[i]);
    if (s > pre * 1.5 || b == 0) beatsOk++; else std::printf("beat %d weak: %.2f vs %.2f\n", b, s, pre);
  }
  auto w = writeWavFloat(out);
  FILE* f = std::fopen(argc > 1 ? argv[1] : "render.wav", "wb"); std::fwrite(w.data(), 1, w.size(), f); std::fclose(f);
  std::printf("first sound at sample %d, rms %.4f, peak %.3f, blocks with hits %ld, beats with attack %d/16\n", firstKick, rms, peak, hitsCount, beatsOk);
  return (firstKick >= 0 && firstKick < 8 && peak > 0.05 && peak < 1.0 && beatsOk >= (soloKick ? 16 : 12)) ? 0 : 1;
}
