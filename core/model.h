// PASSO-16: the data the sequencer plays (patterns, kit). Plain fixed-size structs, so a whole
// Model can be copied into the audio thread's buffer without allocating.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

namespace passo {

constexpr int NT = 16;     // tracks
constexpr int MAXS = 64;   // steps per pattern
constexpr int NP = 17;     // parameters per track: the 16 encoders of the BeatStep (CC 20..35) + saturation (CC 36)
constexpr int NRR = 8;     // round-robin: alternative sounds per track
constexpr int NPAT = 128;  // most patterns in a project (a MIDI Program Change reaches 0..127)
constexpr int NPAT0 = 8;   // the ones a project always has; the others are made from the page

enum Param {
  P_TUNE, P_START, P_LEN, P_SLICES, P_SLICE, P_REV, P_LEVEL, P_PAN,
  P_CUT, P_RES, P_FTYPE, P_ATK, P_DEC, P_DLY, P_RVB, P_VEL,
  P_DRIVE
};

struct ParamInfo {
  const char* key;
  const char* name;
  int min, max, def;
};
extern const ParamInfo kParams[NP];
extern const int kSlices[6];

// trig conditions: 0 always, 1..9 A:B, 10 fill, 11 not fill
constexpr int kNumConds = 12;
extern const char* const kCondNames[kNumConds];
bool condPasses(int cond, int64_t loop, bool fill);

struct Trig {
  uint8_t on = 0;
  uint8_t prob = 100;
  uint8_t cond = 0;
  uint8_t pad = 0;
  uint32_t lockMask = 0;   // bit k: lock[k] overrides the track's parameter k on this step
  int8_t lock[NP] = {};
  bool locked(int k) const { return (lockMask >> k) & 1; }
};

struct Pattern {
  int len = 16;
  char name[32] = {};        // UTF-8, empty = just "P<n>"
  Trig tr[NT][MAXS];
};

struct Track {
  int16_t p[NP];
  char name[16];
  uint8_t mute = 0, solo = 0;
  uint8_t midiCh = 0;      // 0 = no MIDI out, 1..16
  uint8_t midiNote = 60;
  uint8_t choke = 0;       // 0 = none, 1..4: a hit silences the other tracks of the same group
  uint8_t rrMode = 0;      // round-robin: 0 off, 1 cycle, 2 random (the sounds are in the engine)
};

// everything but the patterns
struct ModelHead {
  Track trk[NT];
  int npat = NPAT0;        // patterns in use: pat[0..npat)
  int swing = 54;          // 50..75 %
  int vol = 80;            // 0..100
  int selT = 0, selS = -1; // what the BeatStep encoders edit: the track, or one step of it (p-lock)
  int reqPattern = 0;      // pattern asked by the page; the engine switches at the end of the loop
  uint32_t reqSeq = 0;
  uint8_t reqNow = 0;      // ...or right away (another folder of patterns)
  uint8_t fill = 0, recLive = 0, internalPlay = 0;
  uint8_t padSelect = 1;   // playing a pad also selects its track (the encoders follow)
};

struct Model : ModelHead {
  Pattern pat[NPAT];
  Model() = default;
  // only the patterns in use are copied (all 128 are 3.7 MB, and this happens at every edit)
  Model(const Model& o) : ModelHead(o) { for (int p = 0; p < npat; p++) pat[p] = o.pat[p]; }
  Model& operator=(const Model& o) {
    if (this == &o) return *this;
    ModelHead::operator=(o);
    for (int p = 0; p < npat; p++) pat[p] = o.pat[p];
    return *this;
  }
};

// a text into a fixed buffer, never cutting a UTF-8 character in half
void copyName(char* dst, size_t cap, const std::string& src);
// "P9" or "P9 · Strofa"
std::string patternLabel(int p, const std::string& name);

void defaultModel(Model& m);
const char* defaultTrackName(int t);
void demoModel(Model& m);
int clampParam(int k, int v);
inline bool anySolo(const Model& m) {
  for (int t = 0; t < NT; t++) if (m.trk[t].solo) return true;
  return false;
}
inline bool audible(const Model& m, int t, bool solo) { return solo ? m.trk[t].solo : !m.trk[t].mute; }

}  // namespace passo
