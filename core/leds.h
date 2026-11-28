// The BeatStep's pad lights: in control mode a pad lights up when it receives its own note
// (note on = lit, note off = dark). PASSO-16 opens the BeatStep's MIDI output itself (WinMM),
// so it works in Ableton too, where a VST3 cannot send MIDI out.
//
// NB: with the classic Windows MIDI driver a port can be open in one program only: if the DAW
// has the BeatStep *output* enabled, opening it here fails (the page says so).
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace passo {

class PadLeds {
 public:
  ~PadLeds();
  // opens the first output whose name contains "beatstep" (case insensitive)
  bool open();
  void close();
  bool isOpen() const { return handle_ != nullptr || fakeOpen_; }
  const std::string& status() const { return status_; }
  void note(int ch, int note, bool on);

  // tests: pretend a BeatStep is there and log what would be sent (no real port opened)
  static void fakeDevice(bool present);
  std::vector<std::pair<int, int>> fakeSent;   // (status byte, note)

 private:
  void* handle_ = nullptr;
  bool fakeOpen_ = false;
  std::string status_ = "BeatStep non trovato";
};

}  // namespace passo
