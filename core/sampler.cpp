#include "sampler.h"

#include <algorithm>
#include <cmath>

namespace passo {

namespace {
inline float mono(const Sample& s, int i) { return s.stereo() ? 0.5f * (s.L[i] + s.R[i]) : s.L[i]; }
}  // namespace

std::vector<int> detectTransients(const Sample& s, int sens, double minGapSec, int maxPoints) {
  std::vector<int> pts{0};
  const int n = s.frames();
  if (n < 64) return pts;
  const int hop = std::max(32, (int)std::lround(s.sr / 187.5));   // ~5.3 ms
  const int win = hop * 2;
  const int nf = std::max(0, (n - win) / hop + 1);
  if (nf < 4) return pts;
  // energy of the first difference (weights the highs: attacks stand out from sustained bass)
  // plus a little plain energy, per frame, in dB
  std::vector<double> le(nf);
  double top = -200;
  for (int k = 0; k < nf; k++) {
    double e = 0;
    int a = k * hop;
    float prev = a > 0 ? mono(s, a - 1) : 0.f;
    for (int i = a; i < a + win; i++) {
      float x = mono(s, i), d = x - prev;
      e += d * d + 0.25 * x * x;
      prev = x;
    }
    le[k] = 10 * std::log10(e / win + 1e-12);
    top = std::max(top, le[k]);
  }
  sens = std::max(0, std::min(100, sens));
  const double rise = 18.0 - 15.0 * sens / 100.0;   // dB of jump over the frames just before
  const double floorDb = top - (30.0 + 25.0 * sens / 100.0);   // quieter than this is noise
  std::vector<double> d(nf, 0.0);
  for (int k = 1; k < nf; k++) {
    double before = le[k - 1];
    for (int j = 2; j <= 3 && k - j >= 0; j++) before = std::min(before, le[k - j]);
    d[k] = le[k] > floorDb ? le[k] - before : 0;
  }
  const int minGap = std::max(hop, (int)(minGapSec * s.sr));
  for (int k = 1; k + 1 < nf && (int)pts.size() < maxPoints; k++) {
    if (d[k] < rise || d[k] < d[k - 1] || d[k] < d[k + 1]) continue;
    // where the hit really starts: the 1 ms step with the biggest jump of energy around this frame
    // (plain energy, so the loud attack wins over a wobble in a tail), then back to the zero
    // crossing just before it (no click at the start of the slice)
    const int fh = std::max(8, (int)(s.sr * 0.001));
    int a = std::max(fh, (k - 2) * hop), b = std::min(n - fh, k * hop + win);
    double prevE = -1, best = 0;
    int at = a;
    for (int i = a; i + fh <= b; i += fh) {
      double e = 0;
      for (int j = i; j < i + fh; j++) { float x = mono(s, j), d = x - mono(s, j - 1); e += d * d + 0.25 * x * x; }
      if (i > a && e - prevE > best) { best = e - prevE; at = i; }   // biggest jump in energy
      prevE = e;
    }
    at = std::max(0, at - fh);   // the jump can start in the step before: better 1 ms early than a cut attack
    int lim = std::max(0, at - fh);
    while (at > lim && std::fabs(mono(s, at - 1)) > 1e-4f && !(mono(s, at - 1) <= 0 && mono(s, at) > 0) &&
           !(mono(s, at - 1) >= 0 && mono(s, at) < 0))
      at--;
    if (at - pts.back() < minGap) continue;
    pts.push_back(at);
  }
  return pts;
}

Sample* copyRegion(const Sample& s, int a, int b) {
  const int n = s.frames();
  a = std::max(0, std::min(n, a));
  b = std::max(a, std::min(n, b));
  auto* o = new Sample();
  o->sr = s.sr;
  o->builtin = false;
  o->L.assign(s.L.begin() + a, s.L.begin() + b);
  if (s.stereo()) o->R.assign(s.R.begin() + a, s.R.begin() + b);
  return o;
}

std::string editSample(Sample& s, const std::string& op, int a, int b, double db) {
  const int n = s.frames();
  if (a >= b) { a = 0; b = n; }
  a = std::max(0, std::min(n, a));
  b = std::max(a, std::min(n, b));
  const int len = b - a;
  auto each = [&](auto fn) {
    for (int i = a; i < b; i++) {
      s.L[i] = fn(s.L[i], i);
      if (s.stereo()) s.R[i] = fn(s.R[i], i);
    }
  };
  if (op == "trim") {
    if (len < 64) return "selezione troppo corta";
    s.L = std::vector<float>(s.L.begin() + a, s.L.begin() + b);
    if (s.stereo()) s.R = std::vector<float>(s.R.begin() + a, s.R.begin() + b);
    return {};
  }
  if (op == "cut") {
    if (n - len < 64) return "resterebbe troppo poco";
    s.L.erase(s.L.begin() + a, s.L.begin() + b);
    if (s.stereo()) s.R.erase(s.R.begin() + a, s.R.begin() + b);
    return {};
  }
  if (len < 2) return "selezione vuota";
  if (op == "normalize") {   // the selection to -0.3 dBFS peak
    float pk = 0;
    for (int i = a; i < b; i++) pk = std::max(pk, std::max(std::fabs(s.L[i]), s.stereo() ? std::fabs(s.R[i]) : 0.f));
    if (pk < 1e-6f) return "è silenzio";
    const float g = std::pow(10.f, -0.3f / 20.f) / pk;
    each([g](float x, int) { return x * g; });
    return {};
  }
  if (op == "gain") {
    const float g = (float)std::pow(10.0, std::max(-48.0, std::min(24.0, db)) / 20.0);
    each([g](float x, int) { return x * g; });
    return {};
  }
  if (op == "fadein") {   // equal-power curve: sounds natural on music, no dip in the middle
    each([&](float x, int i) { return x * (float)std::sin((i - a) / (double)len * 1.5707963267948966); });
    return {};
  }
  if (op == "fadeout") {
    each([&](float x, int i) { return x * (float)std::cos((i - a + 1) / (double)len * 1.5707963267948966); });
    return {};
  }
  if (op == "silence") {
    each([](float, int) { return 0.f; });
    return {};
  }
  if (op == "reverse") {
    std::reverse(s.L.begin() + a, s.L.begin() + b);
    if (s.stereo()) std::reverse(s.R.begin() + a, s.R.begin() + b);
    return {};
  }
  return "modifica sconosciuta";
}

}  // namespace passo
