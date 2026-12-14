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
constexpr int NPAT = 8;    // patterns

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

struct Model {
  Pattern pat[NPAT];
  Track trk[NT];
  int swing = 54;          // 50..75 %
  int vol = 80;            // 0..100
  int selT = 0, selS = -1; // what the BeatStep encoders edit: the track, or one step of it (p-lock)
  int reqPattern = 0;      // pattern asked by the page; the engine switches at the end of the loop
  uint32_t reqSeq = 0;
  uint8_t fill = 0, recLive = 0, internalPlay = 0;
  uint8_t padSelect = 1;   // playing a pad also selects its track (the encoders follow)
};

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
