// Small DSP blocks: lock-free queues, triple buffer, state-variable filter, delay, reverb.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace passo {

// one producer, one consumer, no allocation
template <class T, int N>
class Spsc {
 public:
  bool push(const T& v) {
    int h = head_.load(std::memory_order_relaxed), n = (h + 1) % N;
    if (n == tail_.load(std::memory_order_acquire)) return false;
    buf_[h] = v;
    head_.store(n, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {
    int t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    v = buf_[t];
    tail_.store((t + 1) % N, std::memory_order_release);
    return true;
  }

 private:
  T buf_[N];
  std::atomic<int> head_{0}, tail_{0};
};

// the writer fills back() and publishes it; the reader takes the newest one with update()
template <class T>
class TripleBuffer {
 public:
  T& back() { return buf_[back_]; }
  void publish() { back_ = mid_.exchange(back_ | 4) & 3; }
  bool update() {
    if (!(mid_.load(std::memory_order_acquire) & 4)) return false;
    front_ = mid_.exchange(front_) & 3;
    return true;
  }
  const T& front() const { return buf_[front_]; }
  T& raw(int i) { return buf_[i]; }   // initial fill only, before any reader runs

 private:
  T buf_[3];
  int front_ = 0, back_ = 2;
  std::atomic<int> mid_{1};
};

// Cytomic/Simper TPT state-variable filter, stereo
struct Svf {
  float ic1[2] = {0, 0}, ic2[2] = {0, 0};
  float a1 = 0, a2 = 0, a3 = 0, k = 1;
  int type = 0;   // 0 LP, 1 HP, 2 BP
  void set(double hz, double q, double sr, int t) {
    hz = std::min(hz, sr * 0.45);
    double g = std::tan(3.141592653589793 * hz / sr);
    k = (float)(1.0 / q);
    a1 = (float)(1.0 / (1.0 + g * (g + k)));
    a2 = (float)(g * a1);
    a3 = (float)(g * a2);
    type = t;
  }
  float run(int c, float v0) {
    float v3 = v0 - ic2[c];
    float v1 = a1 * ic1[c] + a2 * v3;
    float v2 = ic2[c] + a2 * ic1[c] + a3 * v3;
    ic1[c] = 2 * v1 - ic1[c];
    ic2[c] = 2 * v2 - ic2[c];
    if (type == 0) return v2;
    if (type == 1) return v0 - k * v1 - v2;
    return v1;
  }
  void reset() { ic1[0] = ic1[1] = ic2[0] = ic2[1] = 0; }
};

// stereo delay with feedback and a lowpass in the loop
struct Delay {
  std::vector<float> L, R;
  int w = 0;
  float lpL = 0, lpR = 0;
  void prepare(double sr) {
    L.assign((size_t)(sr * 2.1), 0.f);
    R.assign(L.size(), 0.f);
    w = 0;
  }
  void process(const float* inL, const float* inR, float* outL, float* outR, int n, double delaySamples, float fb,
               float lpCoef) {
    int size = (int)L.size();
    if (!size) return;
    int d = std::max(1, std::min(size - 1, (int)delaySamples));
    for (int i = 0; i < n; i++) {
      int r = w - d;
      if (r < 0) r += size;
      float yl = L[r], yr = R[r];
      lpL += lpCoef * (yl - lpL);
      lpR += lpCoef * (yr - lpR);
      L[w] = inL[i] + lpL * fb;
      R[w] = inR[i] + lpR * fb;
      outL[i] += lpL;
      outR[i] += lpR;
      if (++w >= size) w = 0;
    }
  }
};

// Freeverb (Jezar, public domain): 8 combs + 4 allpasses per channel
struct Reverb {
  struct Comb {
    std::vector<float> b;
    int i = 0;
    float store = 0;
    float run(float x, float fb, float damp) {
      float y = b[i];
      store = y * (1 - damp) + store * damp;
      b[i] = x + store * fb;
      if (++i >= (int)b.size()) i = 0;
      return y;
    }
  };
  struct Allpass {
    std::vector<float> b;
    int i = 0;
    float run(float x) {
      float bo = b[i];
      b[i] = x + bo * 0.5f;
      if (++i >= (int)b.size()) i = 0;
      return bo - x;
    }
  };
  Comb cL[8], cR[8];
  Allpass aL[4], aR[4];
  void prepare(double sr) {
    static const int ct[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
    static const int at[4] = {556, 441, 341, 225};
    double s = sr / 44100.0;
    for (int k = 0; k < 8; k++) {
      cL[k].b.assign(std::max(1, (int)(ct[k] * s)), 0.f);
      cR[k].b.assign(std::max(1, (int)((ct[k] + 23) * s)), 0.f);
      cL[k].i = cR[k].i = 0;
      cL[k].store = cR[k].store = 0;
    }
    for (int k = 0; k < 4; k++) {
      aL[k].b.assign(std::max(1, (int)(at[k] * s)), 0.f);
      aR[k].b.assign(std::max(1, (int)((at[k] + 23) * s)), 0.f);
      aL[k].i = aR[k].i = 0;
    }
  }
  void process(const float* inL, const float* inR, float* outL, float* outR, int n, float gain) {
    if (cL[0].b.empty()) return;
    const float fb = 0.84f, damp = 0.2f;
    for (int i = 0; i < n; i++) {
      float x = (inL[i] + inR[i]) * 0.015f, l = 0, r = 0;
      for (int k = 0; k < 8; k++) { l += cL[k].run(x, fb, damp); r += cR[k].run(x, fb, damp); }
      for (int k = 0; k < 4; k++) { l = aL[k].run(l); r = aR[k].run(r); }
      outL[i] += l * gain;
      outR[i] += r * gain;
    }
  }
};

}  // namespace passo
