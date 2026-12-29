// Novation Launchpad Mini MK3 as the controller of every PASSO-16 of the project.
//
// One Launchpad for the whole process: PASSO-16 opens its MIDI ports itself (WinMM, like the
// BeatStep's lights), so nothing has to be routed in the DAW and it can move from one PASSO-16
// (one drum) to the next. NB: with the classic Windows driver a port opens in one program only,
// so its second port ("MIDIIN2 / MIDIOUT2 (LPMiniMK3 MIDI)") has to be off in the DAW.
//
//   8 x 8 pads    8 sounds (rows) x 8 steps (columns) of the pattern that is playing
//   arrows        left / right = page of 8 steps, up / down = previous / next PASSO-16
//   Session       the pads are the patterns; left / right (or a pad) = change pattern
//   Drums         the pads are the banks; up / down (or a pad) = change bank
//   > 1, > 2      sounds 1-8 / 9-16
//   Stop/Solo/Mute  press = mute this PASSO-16 (and back), held 1 s = solo
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dsp.h"
#include "model.h"

namespace passo {

class Hub;

// what the Launchpad shows of one PASSO-16 (Hub::padView)
struct PadView {
  int pat = 0, queued = -1, npat = 0, len = 16, step = -1;   // step: the one playing, -1 = stopped
  uint64_t on[NT] = {};       // steps of the pattern `pat`
  uint32_t audible = 0;       // tracks not muted
  bool filled[NPAT] = {};     // patterns with something in
  int bank = 0, bankNext = -1, nbanks = 1;
  bool mute = false, solo = false, silent = false;
  bool locked = false;        // the folder is locked: its steps cannot be changed
  uint32_t version = 0;       // on / filled are read again only when it changes
  int cachedPat = -1;
};

class Launchpad {
 public:
  struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
    bool operator!=(const Rgb& o) const { return !(*this == o); }
  };
  enum Section { STEPS, PATTERNS, BANKS };
  // buttons in "programmer mode": pads = notes 11..88 (row * 10 + column, row 1 at the bottom),
  // top row = CC 91..98, right column = CC 89..19
  enum { UP = 91, DOWN = 92, LEFT = 93, RIGHT = 94, SESSION = 95, DRUMS = 96, KEYS = 97, USER = 98, ARROW1 = 89, ARROW2 = 79, STOP = 19 };

  static Launchpad& get();                // shared by every PASSO-16 in the process
  void acquire();                         // the first one starts it
  void release();                         // the last one stops it (the Launchpad goes back to its own mode)
  std::string status();

  // tests: a pretend Launchpad
  static void fakeDevice(bool present);
  void fakePress(int button, bool down) { in_.push({(uint8_t)button, down}); }
  Rgb led(int button) { std::lock_guard<std::mutex> lk(mu_); return shown_[button]; }
  int selected() { return inst_.load(); }   // number of the PASSO-16 it is on

 private:
  struct Port;                            // the MIDI ports (launchpad.cpp)
  struct Press { uint8_t button; bool down; };
  Launchpad();
  void loop();
  bool open();
  void close();
  void sendFrame(bool all);
  void press(int button, bool down);
  void draw();
  int neighbour(int dir);                 // number of the next / previous PASSO-16, 0 = none
  void goPattern(int n);
  void goBank(int n);

  std::mutex lifeMu_;
  int users_ = 0;
  std::thread th_;
  std::atomic<bool> run_{false};

  std::mutex mu_;                         // status_, shown_
  std::string status_ = "Launchpad non trovato";
  Rgb want_[100], shown_[100];
  std::unique_ptr<Port> port_;
  Spsc<Press, 256> in_;                   // MIDI driver thread -> loop

  // loop thread only
  std::atomic<int> inst_{0};
  std::vector<int> list_;                 // the PASSO-16s there are, by number
  PadView view_;
  int viewInst_ = 0;
  Section section_ = STEPS;
  int page_ = 0, half_ = 0;               // page of 8 steps; sounds 1-8 / 9-16
  int askPat_ = -1, askBank_ = -1;        // asked just now, the engine has not seen it yet
  double askPatAt_ = 0, askBankAt_ = 0;
  double stopAt_ = 0;                     // Stop/Solo/Mute held since (0 = no)
  int stopInst_ = 0;
  int denyPad_ = 0;                       // a step pressed in a locked folder: red for a moment
  double denyUntil_ = 0;
  double retryAt_ = 0, fullAt_ = 0;

  friend struct Port;
};

}  // namespace passo
