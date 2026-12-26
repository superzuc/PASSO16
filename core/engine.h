// PASSO-16 audio engine: plays the Model in time with the host (or its own clock), 16 mono
// sample tracks with p-locks, filter, envelope, delay and reverb sends.
//
// Threads: the hub (page, MIDI CC from the page) owns the Model and publishes copies through
// `models`; the audio thread reads the newest copy at the start of each block. What the audio
// thread changes (live rec, BeatStep encoders) goes back to the hub through `events`.
#pragma once
#include <atomic>
#include <cstdint>
#include <vector>

#include "dsp.h"
#include "model.h"
#include "sample.h"

namespace passo {

struct Transport {
  bool playing = false;
  bool ppqValid = false;
  double ppq = 0;        // quarter notes since the start of the project
  double tempo = 120;
  double sampleRate = 48000;
};

struct MidiIn {
  int offset;
  uint8_t status, d1, d2;
};
struct MidiOut {
  int offset;
  uint8_t status, d1, d2;
};

// hub -> audio
struct Cmd {
  enum Type { HIT, SAMPLE, REC_START, REC_STOP, RR, KIT_ARM } type;   // KIT_ARM: a bank is ready, say when (KIT_GO)
  int t = 0;
  int idx = 0;                   // RR: which alternative sound (0..NRR-1); sample null = empty
  float vel = 1;
  Sample* sample = nullptr;      // SAMPLE: the new sound of track t
  float* recL = nullptr;         // REC_START: buffers of recCap frames
  float* recR = nullptr;
  int recCap = 0;
  int recSrc = 0;                // 0 = the plug-in's output, 1 = its input (side-chain)
  float thr = 0;                 // REC_START: wait until the source goes over this level (0 = start now)
  int pre = 0;                   // REC_START with thr: frames kept from before the sound (pre-roll)
  int a = -1, b = -1;            // HIT: play only frames a..b of the track's sound, dry (sampler preview)
  int64_t at = -1;               // KIT_ARM: the 16th of the project it has to be in for (-1 = the end of the loop)
};

// audio -> hub
struct Event {
  enum Type { REC_TRIG, CC_PARAM, FREE_SAMPLE, REC_DONE, PAD_SELECT, PAD_MUTE, PAD_SOLO, PAD_FOLLOW, KIT_GO } type;
  // KIT_GO: put the prepared bank in now (the last step of the loop has just started, or it's stopped)
  int t = 0, s = 0, k = 0, v = 0, pat = 0;
  Sample* sample = nullptr;      // FREE_SAMPLE
  float* recL = nullptr;         // REC_DONE (v = frames)
  float* recR = nullptr;
};

class Engine {
 public:
  Engine();
  void prepare(double sr, int maxBlock);
  // in: optional side-chain input (may be null). Adds MIDI to send into midiOut.
  void process(const Transport& tr, const MidiIn* midi, int nMidi, const float* inL, const float* inR, float* outL,
               float* outR, int n, std::vector<MidiOut>* midiOut);

  // "Change exactly there": the 16th note (from the start of the project) for the next pattern / bank
  // asked by the host; -1 = at the end of the loop, as always. Audio thread, before process().
  void setChangeAt(int64_t step16) { at_ = step16; }
  int64_t changeAt() const { return at_; }

  TripleBuffer<Model> models;
  Spsc<Cmd, 256> cmds;
  Spsc<Event, 1024> events;

  // read by the page (poll)
  std::atomic<int> curPattern{0}, queuedPattern{-1}, playStep{-1};
  std::atomic<bool> rolling{false}, hostPlaying{false}, recording{false};
  std::atomic<bool> recArmed{false};  // recording asked with a threshold, still waiting for the sound
  std::atomic<int> recFrames{0};      // frames recorded so far
  std::atomic<float> inPeak{0}, outPeak{0};   // highest level since the hub last took it (meters)
  std::atomic<uint32_t> hits{0};      // for the page (it takes them)
  std::atomic<uint32_t> ledHits{0};   // for the BeatStep pad lights (the hub takes them)
  // what the BeatStep pads do, from the MIDI channel they send on (CHAN + pad on the BeatStep):
  // 0 = play (ch 1), 1 = select track (ch 2), 2 = mute (ch 3), 3 = solo (ch 4)
  std::atomic<int> padMode{0};
  std::atomic<double> tempo{120};
  // the whole PASSO-16 muted (Launchpad: Stop/Solo/Mute): the sequencer goes on in time without
  // playing; what is sounding fades out in 10 ms. Pads and previews still play.
  std::atomic<bool> silent{false};
  // when the host last called process() (seconds, steady clock). Some hosts (REAPER with the
  // transport stopped, a track not armed) do not run the plug-in at all: the hub then answers
  // the page itself, so the interface keeps working.
  std::atomic<double> lastProcess{0};
  static double now();
  bool processing() const { return now() - lastProcess.load(std::memory_order_relaxed) < 0.25; }
  std::atomic<int> sampleFrames[NT];

  const Sample* sampleOf(int t) const { return slot_[t]; }   // audio thread only

 private:
  struct Voice {
    bool active = false;
    const Sample* s = nullptr;
    double pos = 0, inc = 1, start = 0, end = 0;
    bool rev = false;
    int atkN = 1, atkPos = 0;
    float env = 0, decCoef = 1;
    bool hold = true;
    int64_t life = 0;          // samples left (decay end), -1 = until the sample ends
    float fade = 1, fadeStep = 0;
    float vel = 1;
    Trig locks;
    Svf filt;
    int lastCut = -1, lastRes = -1, lastType = -1;
    bool raw = false;          // sampler preview: no filter, drive, envelope or sends
  };
  struct Hit {
    int offset, t;
    Trig trig;
    float vel;
    bool hasTrig;
    int a = -1, b = -1;        // region (sampler preview)
  };

  void startVoice(int t, const Trig* trig, float vel, const Model& m, int a = -1, int b = -1);
  void renderVoice(Voice& v, int t, const Model& m, float* L, float* R, int from, int to);
  void scheduleStep(int step, int offset, const Model& m, std::vector<MidiOut>* midiOut, double spp);
  int eff(const Voice& v, const Model& m, int t, int k) const {
    return v.locks.locked(k) ? v.locks.lock[k] : m.trk[t].p[k];
  }

  double sr_ = 48000;
  int maxBlock_ = 512;
  Voice voice_[NT][2];         // [0] playing, [1] fading out (choke)
  const Sample* slot_[NT];
  const Sample* rr_[NT][NRR] = {};   // round-robin alternatives (slot_ is always one of the choices)
  int rrPos_[NT] = {};
  void retire(const Sample* s) { if (s && !s->builtin) retired_.push_back(const_cast<Sample*>(s)); }
  std::vector<Sample*> retired_;   // replaced samples waiting for their voices to end
  bool kitArmed_ = false;          // a bank waits for the end of the loop (KIT_ARM -> KIT_GO)...
  int64_t kitAt_ = -1;             // ...or for this 16th
  int64_t at_ = -1;                // see setChangeAt
  int64_t queuedAt_ = -1;          // the 16th queued_ starts on (-1 = the end of the loop)
  void queue(int r, bool roll);    // go to pattern r: now if stopped, else at the end of the loop
  std::vector<Hit> hitsBlock_;
  std::vector<float> busL_, busR_, dlyL_, dlyR_, rvbL_, rvbR_;
  Delay delay_;
  Reverb reverb_;

  // sequencer
  bool wasRolling_ = false;
  bool wasSilent_ = false;
  double expectPpq_ = -1;
  int64_t nextAbs_ = 0;        // next 16th to play, counted from the start of the project
  int curStep_ = 0;
  int64_t loop_ = 0;
  int cur_ = 0, queued_ = -1;
  uint32_t seenReq_ = 0;
  double intPpq_ = 0;          // own clock (host stopped, internal play)
  uint64_t skip_[NT] = {};     // steps just recorded live: do not play them again in this pass
  uint32_t rng_ = 22222;
  int patZone_ = -1;           // big BeatStep knob (CC 7): which pattern it points at
  float masterGain_ = 1.0f;
  int noteOffLeft_[NT];
  uint8_t noteOffMsg_[NT][2];

  // resample
  float* recL_ = nullptr;
  float* recR_ = nullptr;
  int recCap_ = 0, recPos_ = 0, recSrc_ = 0;
  float recThr_ = 0;
  bool recArmed_ = false;
  std::vector<float> preL_, preR_;   // pre-roll ring while armed
  int preW_ = 0, preN_ = 0;
  float rand01() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return (rng_ & 0xFFFFFF) / 16777216.f;
  }
};

}  // namespace passo
