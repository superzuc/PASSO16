#include <algorithm>
#include <cmath>
#include <cstring>

#include "sample.h"

namespace passo {

static uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

Sample* parseWav(const uint8_t* d, size_t n, std::string* err) {
  auto fail = [&](const char* m) -> Sample* { if (err) *err = m; return nullptr; };
  if (n < 12 || std::memcmp(d, "RIFF", 4) || std::memcmp(d + 8, "WAVE", 4)) return fail("non è un file WAV");
  int fmt = 0, ch = 0, bits = 0;
  uint32_t sr = 0;
  const uint8_t* data = nullptr;
  size_t dataLen = 0;
  size_t p = 12;
  while (p + 8 <= n) {
    uint32_t len = rd32(d + p + 4);
    const uint8_t* c = d + p + 8;
    size_t avail = n - (p + 8);
    if (!std::memcmp(d + p, "fmt ", 4) && len >= 16 && avail >= 16) {
      fmt = rd16(c); ch = rd16(c + 2); sr = rd32(c + 4); bits = rd16(c + 14);
      if (fmt == 0xFFFE && len >= 26 && avail >= 26) fmt = rd16(c + 24);   // WAVE_FORMAT_EXTENSIBLE
    } else if (!std::memcmp(d + p, "data", 4)) {
      data = c;
      dataLen = std::min<size_t>(len, avail);
      break;
    }
    p += 8 + len + (len & 1);
  }
  if (!data || ch <= 0 || sr == 0) return fail("WAV senza dati");
  if (!((fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && (bits == 32 || bits == 64))))
    return fail("formato WAV non supportato");
  int bps = bits / 8;
  size_t frames = dataLen / (size_t)(bps * ch);
  if (frames == 0) return fail("WAV vuoto");
  if (frames > (size_t)sr * 600) frames = (size_t)sr * 600;   // 10 minutes is plenty
  auto* s = new Sample();
  s->sr = sr;
  s->L.resize(frames);
  if (ch > 1) s->R.resize(frames);
  auto get = [&](const uint8_t* q) -> float {
    switch (fmt == 3 ? bits + 100 : bits) {
      case 8: return (q[0] - 128) / 128.f;
      case 16: return (int16_t)rd16(q) / 32768.f;
      case 24: { int32_t v = (q[0] << 8) | (q[1] << 16) | (q[2] << 24); return (v >> 8) / 8388608.f; }
      case 32: return (int32_t)rd32(q) / 2147483648.f;
      case 132: { float f; std::memcpy(&f, q, 4); return f; }
      default: { double f; std::memcpy(&f, q, 8); return (float)f; }
    }
  };
  for (size_t i = 0; i < frames; i++) {
    const uint8_t* q = data + i * bps * ch;
    s->L[i] = get(q);
    if (ch > 1) s->R[i] = get(q + bps);
  }
  return s;
}

std::vector<uint8_t> writeWavFloat(const Sample& s) {
  int ch = s.stereo() ? 2 : 1, n = s.frames();
  uint32_t dataLen = (uint32_t)n * ch * 4;
  std::vector<uint8_t> o(44 + dataLen);
  auto w32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) o[at + i] = (uint8_t)(v >> (8 * i)); };
  auto w16 = [&](size_t at, uint16_t v) { o[at] = (uint8_t)v; o[at + 1] = (uint8_t)(v >> 8); };
  std::memcpy(&o[0], "RIFF", 4); w32(4, 36 + dataLen); std::memcpy(&o[8], "WAVEfmt ", 8);
  w32(16, 16); w16(20, 3); w16(22, (uint16_t)ch); w32(24, (uint32_t)s.sr); w32(28, (uint32_t)s.sr * ch * 4);
  w16(32, (uint16_t)(ch * 4)); w16(34, 32); std::memcpy(&o[36], "data", 4); w32(40, dataLen);
  float* f = (float*)&o[44];
  for (int i = 0; i < n; i++) {
    float l = s.L[i];
    std::memcpy(f++, &l, 4);
    if (ch > 1) { float r = s.R[i]; std::memcpy(f++, &r, 4); }
  }
  return o;
}

void trimLeadingSilence(Sample& s, float thr) {
  int n = s.frames(), i = 0;
  while (i < n && std::fabs(s.L[i]) < thr && (!s.stereo() || std::fabs(s.R[i]) < thr)) i++;
  i = std::max(0, i - 64);
  if (i <= 0 || i >= n - 100) return;
  s.L.erase(s.L.begin(), s.L.begin() + i);
  if (s.stereo()) s.R.erase(s.R.begin(), s.R.begin() + i);
}

}  // namespace passo
