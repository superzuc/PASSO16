#include "leds.h"

#include <algorithm>
#include <cctype>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace passo {

static bool gFake = false;
void PadLeds::fakeDevice(bool present) { gFake = present; }

PadLeds::~PadLeds() { close(); }

bool PadLeds::open() {
  if (isOpen()) return true;
  if (gFake) { fakeOpen_ = true; status_ = "luci pad attive (finto)"; return true; }   // tests, any platform
#ifdef _WIN32
  UINT n = midiOutGetNumDevs();
  bool found = false;
  for (UINT i = 0; i < n; i++) {
    MIDIOUTCAPSA caps;
    if (midiOutGetDevCapsA(i, &caps, sizeof caps) != MMSYSERR_NOERROR) continue;
    std::string name = caps.szPname;
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (low.find("beatstep") == std::string::npos) continue;
    found = true;
    HMIDIOUT h = nullptr;
    if (midiOutOpen(&h, i, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
      handle_ = h;
      status_ = "luci pad attive (" + name + ")";
      return true;
    }
  }
  status_ = found ? "uscita del BeatStep occupata: disattivala nelle preferenze MIDI della DAW"
                  : "BeatStep non trovato";
  return false;
#else
  status_ = "BeatStep non trovato";
  return false;
#endif
}

void PadLeds::close() {
#ifdef _WIN32
  if (handle_) {
    midiOutReset((HMIDIOUT)handle_);
    midiOutClose((HMIDIOUT)handle_);
  }
#endif
  handle_ = nullptr;
  fakeOpen_ = false;
}

void PadLeds::note(int ch, int note, bool on) {
  int st = (on ? 0x90 : 0x80) | (ch & 15);
  if (fakeOpen_) { fakeSent.push_back({st, note}); return; }
#ifdef _WIN32
  if (!handle_) return;
  DWORD msg = (DWORD)st | ((DWORD)(note & 127) << 8) | ((DWORD)(on ? 127 : 0) << 16);
  if (midiOutShortMsg((HMIDIOUT)handle_, msg) != MMSYSERR_NOERROR) {   // unplugged
    close();
    status_ = "BeatStep scollegato";
  }
#endif
}

}  // namespace passo
