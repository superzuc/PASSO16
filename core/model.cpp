#include "model.h"

#include <algorithm>

namespace passo {

const ParamInfo kParams[NP] = {
    {"tune", "Tune", -24, 24, 0},     {"start", "Start", 0, 127, 0},
    {"len", "Lunghezza", 0, 127, 127}, {"slices", "N. slice", 0, 5, 0},
    {"slice", "Slice", 0, 31, 0},      {"rev", "Reverse", 0, 1, 0},
    {"level", "Livello", 0, 127, 100}, {"pan", "Pan", -64, 63, 0},
    {"cut", "Cutoff", 0, 127, 127},    {"res", "Risonanza", 0, 127, 0},
    {"ftype", "Filtro", 0, 2, 0},      {"atk", "Attacco", 0, 127, 0},
    {"dec", "Decay", 0, 127, 127},     {"dly", "Delay", 0, 127, 0},
    {"rvb", "Riverbero", 0, 127, 0},   {"vel", "Velocity", 0, 127, 100},
    {"drive", "Saturazione", 0, 127, 0},
};
const int kSlices[6] = {1, 2, 4, 8, 16, 32};
const char* const kCondNames[kNumConds] = {"Sempre", "1:2", "2:2", "1:3", "2:3", "3:3",
                                           "1:4",    "2:4", "3:4", "4:4", "Fill", "!Fill"};

bool condPasses(int cond, int64_t loop, bool fill) {
  static const int A[10] = {0, 1, 2, 1, 2, 3, 1, 2, 3, 4};
  static const int B[10] = {1, 2, 2, 3, 3, 3, 4, 4, 4, 4};
  if (cond <= 0 || cond >= kNumConds) return true;
  if (cond == 10) return fill;
  if (cond == 11) return !fill;
  int64_t l = loop < 0 ? 0 : loop;
  return l % B[cond] == A[cond] - 1;
}

int clampParam(int k, int v) { return std::max(kParams[k].min, std::min(kParams[k].max, v)); }

static const char* kNames[NT] = {"KICK",   "SNARE", "CLAP", "HH CHIUSO", "HH APERTO", "TOM BASSO",
                                 "TOM ALTO", "RIM", "CAMPANA", "SHAKER", "PIATTO", "ZAP",
                                 "BASSO", "STAB", "BLIP", "RISER"};

const char* defaultTrackName(int t) { return kNames[t & (NT - 1)]; }

void copyName(char* dst, size_t cap, const std::string& src) {
  size_t n = std::min(src.size(), cap - 1);
  while (n > 0 && n < src.size() && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
  std::memset(dst, 0, cap);
  std::memcpy(dst, src.data(), n);
}

std::string patternLabel(int p, const std::string& name) {
  std::string s = "P" + std::to_string(p + 1);
  return name.empty() ? s : s + " \xC2\xB7 " + name;
}

// in place: a temporary Model (3.7 MB) would not fit on a 1 MB Windows thread stack
void defaultModel(Model& m) {
  m.npat = NPAT0;
  for (auto& P : m.pat) {
    P.len = 16;
    std::memset(P.name, 0, sizeof P.name);
    for (auto& row : P.tr) for (auto& g : row) g = Trig();
  }
  m.swing = 54; m.vol = 80; m.selT = 0; m.selS = -1;
  m.reqPattern = 0; m.reqSeq = 0; m.reqNow = 0; m.fill = 0; m.recLive = 0; m.internalPlay = 0; m.padSelect = 1;
  for (int t = 0; t < NT; t++) {
    Track& k = m.trk[t];
    for (int p = 0; p < NP; p++) k.p[p] = (int16_t)kParams[p].def;
    std::memset(k.name, 0, sizeof k.name);
    std::strncpy(k.name, kNames[t], sizeof k.name - 1);
    k.mute = k.solo = 0;
    k.midiCh = 0;
    k.midiNote = 60;
    k.choke = 0;
    k.rrMode = 0;
  }
}

void demoModel(Model& m) {
  defaultModel(m);
  auto set = [&](int t, int p, int v) { m.trk[t].p[p] = (int16_t)v; };
  set(2, P_RVB, 30);
  set(3, P_LEVEL, 80);
  set(4, P_DEC, 60); set(4, P_LEVEL, 85);
  set(10, P_LEVEL, 75);
  set(12, P_DEC, 70); set(12, P_CUT, 85); set(12, P_LEVEL, 105);
  set(13, P_DLY, 45); set(13, P_RVB, 30); set(13, P_DEC, 75); set(13, P_LEVEL, 90);
  set(15, P_LEVEL, 80); set(15, P_RVB, 40);

  Pattern& P = m.pat[0];
  auto put = [&](int t, int s) -> Trig& {
    Trig& g = P.tr[t][s];
    g = Trig();
    g.on = 1;
    return g;
  };
  auto lock = [](Trig& g, int k, int v) { g.lock[k] = (int8_t)v; g.lockMask |= (1u << k); };
  for (int s : {0, 4, 8, 12}) put(0, s);
  put(0, 10).prob = 40;
  put(1, 4); put(1, 12);
  lock(put(2, 12), P_RVB, 45);
  for (int s = 0; s < 16; s += 2) { Trig& g = put(3, s); if (s % 4) lock(g, P_VEL, 65); }
  { Trig& g = put(3, 15); g.prob = 50; lock(g, P_VEL, 50); }
  for (int s : {2, 6, 10, 14}) put(4, s);
  put(7, 7).prob = 60;
  put(7, 15).cond = 1;
  const int bl[5][2] = {{0, 0}, {3, 0}, {6, 12}, {8, -2}, {11, 0}};
  for (auto& b : bl) { Trig& g = put(12, b[0]); if (b[1]) lock(g, P_TUNE, b[1]); }
  { Trig& g = put(12, 14); lock(g, P_TUNE, 3); lock(g, P_CUT, 110); }
  put(13, 6).cond = 1;
  put(15, 8).cond = 9;

  m.pat[1] = m.pat[0];
  Pattern& Q = m.pat[1];
  Q.tr[10][0] = Trig(); Q.tr[10][0].on = 1;
  for (int s : {12, 13}) { Q.tr[5][s] = Trig(); Q.tr[5][s].on = 1; }
  for (int s : {14, 15}) { Q.tr[6][s] = Trig(); Q.tr[6][s].on = 1; }
  Q.tr[4][14] = Trig();
}

}  // namespace passo
