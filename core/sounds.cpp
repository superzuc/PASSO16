// The 16 built-in sounds, synthesised in code (same recipes as the browser version).
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>

#include "sample.h"

namespace passo {

namespace {
constexpr double SR = 48000;
constexpr double TAU = 6.283185307179586;

struct Rng {
  uint32_t s = 0x9E3779B9u;
  float operator()() {   // -1..1
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return (float)((s & 0xFFFFFF) / 8388607.5 - 1.0);
  }
};

Sample* mk(double sec, const std::function<void(std::vector<float>&, int, Rng&)>& fn) {
  auto* s = new Sample();
  s->sr = SR;
  s->builtin = true;
  int n = (int)(SR * sec);
  s->L.assign(n, 0.f);
  Rng r;
  fn(s->L, n, r);
  float m = 0;
  for (float x : s->L) m = std::max(m, std::fabs(x));
  if (m > 0) for (float& x : s->L) x *= 0.9f / m;
  return s;
}

double sq(double ph) { return std::sin(ph) > 0 ? 1.0 : -1.0; }
double metal(double t, const double* fs, int n, double mul) {
  double a = 0;
  for (int i = 0; i < n; i++) a += sq(TAU * fs[i] * mul * t);
  return a / n;
}
const double MF[6] = {205.3, 304.4, 369.6, 522.7, 540, 800};

Sample* hat(double sec, double dk) {
  return mk(sec, [dk](std::vector<float>& d, int n, Rng& nz) {
    double y = 0, xp = 0, y2 = 0, xp2 = 0;
    for (int i = 0; i < n; i++) {
      double t = i / SR, x = metal(t, MF, 6, 1.7) * .6 + nz() * .4;
      y = .7 * (y + x - xp); xp = x;
      y2 = .7 * (y2 + y - xp2); xp2 = y;
      d[i] = (float)(y2 * std::exp(-t * dk));
    }
  });
}
Sample* tom(double f0, double f1) {
  return mk(.5, [f0, f1](std::vector<float>& d, int n, Rng&) {
    double ph = 0;
    for (int i = 0; i < n; i++) {
      double t = i / SR;
      ph += TAU * (f1 + (f0 - f1) * std::exp(-t * 12)) / SR;
      d[i] = (float)(std::sin(ph) * std::exp(-t * 7));
    }
  });
}

Sample* make(int t) {
  switch (t) {
    case 0:   // kick: fast pitch drop, click, a little saturation
      return mk(.6, [](std::vector<float>& d, int n, Rng& nz) {
        double ph = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          ph += TAU * (48 + 260 * std::exp(-t * 45) + 60 * std::exp(-t * 9)) / SR;
          double body = std::sin(ph) * std::exp(-t * 6);
          double click = (std::sin(TAU * 1800 * t) * .6 + nz() * .5) * std::exp(-t * 400);
          d[i] = (float)std::tanh((body + click) * 1.8);
        }
      });
    case 1:   // snare
      return mk(.35, [](std::vector<float>& d, int n, Rng& nz) {
        double ph = 0, y = 0, xp = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          ph += TAU * (185 - 30 * t) / SR;
          double x = nz();
          y = .85 * (y + x - xp); xp = x;
          d[i] = (float)(std::sin(ph) * std::exp(-t * 22) * .7 + y * std::exp(-t * 12) * .8);
        }
      });
    case 2:   // clap
      return mk(.4, [](std::vector<float>& d, int n, Rng& nz) {
        double y = 0, xp = 0, l = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR, e = 0;
          for (double o : {0.0, .011, .022}) if (t >= o && t < o + .011) e = std::exp(-(t - o) * 180);
          if (t >= .033) e = std::exp(-(t - .033) * 13);
          double x = nz();
          y = .9 * (y + x - xp); xp = x;
          l += .35 * (y - l);
          d[i] = (float)(l * e);
        }
      });
    case 3: return hat(.12, 45);
    case 4: return hat(.7, 6);
    case 5: return tom(130, 85);
    case 6: return tom(210, 150);
    case 7:   // rim
      return mk(.06, [](std::vector<float>& d, int n, Rng&) {
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          d[i] = (float)((std::sin(TAU * 1700 * t) * .5 + std::sin(TAU * 480 * t) * .6) * std::exp(-t * 90));
        }
      });
    case 8:   // cowbell
      return mk(.4, [](std::vector<float>& d, int n, Rng&) {
        const double f[2] = {540, 800};
        double l = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          l += .3 * (metal(t, f, 2, 1) - l);
          d[i] = (float)(l * (std::exp(-t * 25) * .6 + std::exp(-t * 7) * .4));
        }
      });
    case 9:   // shaker
      return mk(.16, [](std::vector<float>& d, int n, Rng& nz) {
        double y = 0, xp = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR, x = nz();
          y = .6 * (y + x - xp); xp = x;
          d[i] = (float)(y * (t < .02 ? t / .02 : std::exp(-(t - .02) * 28)));
        }
      });
    case 10:  // crash
      return mk(1.8, [](std::vector<float>& d, int n, Rng& nz) {
        double y = 0, xp = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR, x = metal(t, MF, 6, 2.3) * .5 + nz() * .5;
          y = .75 * (y + x - xp); xp = x;
          d[i] = (float)(y * std::exp(-t * 2.2));
        }
      });
    case 11:  // zap
      return mk(.2, [](std::vector<float>& d, int n, Rng&) {
        double ph = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          ph += TAU * (90 + 2400 * std::exp(-t * 30)) / SR;
          d[i] = (float)(std::sin(ph) * std::exp(-t * 14));
        }
      });
    case 12:  // bass, A1
      return mk(1, [](std::vector<float>& d, int n, Rng&) {
        double ph = 0, l = 0, l2 = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          ph = std::fmod(ph + 55 / SR, 1.0);
          double a = .04 + .25 * std::exp(-t * 9);
          l += a * (ph * 2 - 1 - l);
          l2 += a * (l - l2);
          d[i] = (float)(l2 * std::exp(-t * 2.5));
        }
      });
    case 13:  // minor 7th stab
      return mk(.9, [](std::vector<float>& d, int n, Rng&) {
        const double fs[4] = {220, 261.63, 329.63, 392};
        double ph[4] = {0, 0, 0, 0}, l = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR, x = 0;
          for (int k = 0; k < 4; k++) {
            ph[k] = std::fmod(ph[k] + fs[k] * (1 + (k - 1.5) * .002) / SR, 1.0);
            x += ph[k] * 2 - 1;
          }
          l += (.05 + .3 * std::exp(-t * 6)) * (x / 4 - l);
          d[i] = (float)(l * std::exp(-t * 3));
        }
      });
    case 14:  // blip
      return mk(.1, [](std::vector<float>& d, int n, Rng&) {
        for (int i = 0; i < n; i++) {
          double t = i / SR;
          d[i] = (float)(sq(TAU * 880 * t) * .5 * std::exp(-t * 40));
        }
      });
    default:  // riser
      return mk(1.2, [](std::vector<float>& d, int n, Rng& nz) {
        double l = 0;
        for (int i = 0; i < n; i++) {
          double t = i / SR, u = t / 1.2;
          l += (.005 + .5 * u * u) * (nz() - l);
          d[i] = (float)(l * u * (t < 1.15 ? 1 : std::max(0.0, (1.2 - t) / .05)));
        }
      });
  }
}
}  // namespace

const Sample* builtinSample(int t) {
  static Sample* all[16] = {};
  static std::once_flag once;
  std::call_once(once, [] { for (int i = 0; i < 16; i++) all[i] = make(i); });
  return all[t & 15];
}

}  // namespace passo
