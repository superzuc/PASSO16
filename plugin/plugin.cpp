// PASSO-16 VST3: a 16-track sample groovebox as an instrument plug-in.
//
//   MIDI in   notes 36..51 play tracks 1..16 (the BeatStep pads; on channel 2/3/4 they select /
//             mute / solo the track instead), CC 20..35 move the 16 knobs of the selected track or
//             step (the encoders; VST3 gets CCs through IMidiMapping), CC 7 picks the pattern (big knob)
//   lights    the BeatStep pads light up with the hits (core/leds.h, its own MIDI out)
//   audio out stereo; optional side-chain in ("Ingresso") for sampling
//   MIDI out  per-track notes for external synths (REAPER routes them; Ableton ignores VST3 MIDI out)
//
// No GUI window: the controls are the page at http://<pc>:8092/ (the "Apri pannello" parameter
// opens it in the browser). The host's transport and tempo drive the sequencer.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"
#include "public.sdk/source/vst/vstparameters.h"

#include "../core/engine.h"
#include "../core/hub.h"
#include "version.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace passo {

static const FUID kProcUID(0x6216741E, 0x05B943E5, 0x92C9DC6D, 0x76C6C4F4);
static const FUID kCtrlUID(0xF58495A7, 0x848F4710, 0x93A25700, 0x89E8B38B);

enum : ParamID { PID_OPEN = 0, PID_CC0 = 100, PID_KNOB = 200, PID_PATTERN = 300 };   // PID_CC0 + k = encoder k (CC 20 + k), PID_KNOB = big knob (CC 7); hidden
// PID_PATTERN: "Pattern" P1..P8, set by the host (automation, a script like the GL-8 bridge in
// REAPER) or by a MIDI Program Change 0..7. Like the knob: while it plays the change waits for
// the end of the loop.

//------------------------------------------------------------------------ processor
class Proc : public AudioEffect {
 public:
  Proc() {
    setControllerClass(kCtrlUID);
    processContextRequirements.needTempo().needProjectTimeMusic().needTransportState();
  }

  tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
    tresult r = AudioEffect::initialize(context);
    if (r != kResultOk) return r;
    addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
    addAudioInput(STR16("Ingresso"), SpeakerArr::kStereo, kAux, 0);
    addEventInput(STR16("MIDI In"), 16);
    addEventOutput(STR16("MIDI Out"), 16);
    engine_ = std::make_unique<Engine>();
    engine_->prepare(48000, 1024);
    hub_ = std::make_unique<Hub>(*engine_);
    hub_->start(8092);
    midiIn_.reserve(512);
    midiOut_.reserve(512);
    return kResultOk;
  }

  tresult PLUGIN_API terminate() SMTG_OVERRIDE {
    if (hub_) hub_->stop();
    hub_.reset();
    engine_.reset();
    return AudioEffect::terminate();
  }

  // the controller learns the page's port (for "Apri pannello")
  tresult PLUGIN_API connect(IConnectionPoint* other) SMTG_OVERRIDE {
    tresult r = AudioEffect::connect(other);
    if (r == kResultOk && hub_) {
      if (IPtr<IMessage> msg = owned(allocateMessage())) {
        msg->setMessageID("p16port");
        msg->getAttributes()->setInt("port", hub_->port());
        sendMessage(msg);
      }
    }
    return r;
  }

  tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs,
                                        int32 numOuts) SMTG_OVERRIDE {
    if (numOuts != 1 || outputs[0] != SpeakerArr::kStereo) return kResultFalse;
    if (numIns > 1) return kResultFalse;
    if (numIns == 1 && inputs[0] != SpeakerArr::kStereo && inputs[0] != SpeakerArr::kMono) return kResultFalse;
    return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
  }

  tresult PLUGIN_API canProcessSampleSize(int32 s) SMTG_OVERRIDE { return s == kSample32 ? kResultTrue : kResultFalse; }

  tresult PLUGIN_API setupProcessing(ProcessSetup& setup) SMTG_OVERRIDE {
    sr_ = setup.sampleRate > 0 ? setup.sampleRate : 48000;
    maxBlock_ = std::max(64, (int)setup.maxSamplesPerBlock);
    engine_->prepare(sr_, maxBlock_);
    hub_->setSampleRate(sr_);
    return AudioEffect::setupProcessing(setup);
  }

  tresult PLUGIN_API setState(IBStream* state) SMTG_OVERRIDE {
    IBStreamer s(state, kLittleEndian);
    int32 ver = 0, len = 0;
    if (!s.readInt32(ver) || !s.readInt32(len) || len <= 0 || len > 64 * 1024 * 1024) return kResultFalse;
    std::string json((size_t)len, '\0');
    if (s.readRaw(&json[0], len) != len) return kResultFalse;
    return hub_->loadState(json) ? kResultOk : kResultFalse;
  }
  tresult PLUGIN_API getState(IBStream* state) SMTG_OVERRIDE {
    IBStreamer s(state, kLittleEndian);
    std::string json = hub_->saveState();
    s.writeInt32(1);
    s.writeInt32((int32)json.size());
    s.writeRaw(json.data(), (int32)json.size());
    return kResultOk;
  }

  tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE {
    midiIn_.clear();
    midiOut_.clear();
    // encoders: CCs mapped to hidden parameters
    if (data.inputParameterChanges) {
      int32 n = data.inputParameterChanges->getParameterCount();
      for (int32 i = 0; i < n; i++) {
        IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
        if (!q) continue;
        ParamID id = q->getParameterId();
        int32 off;
        ParamValue v;
        if (id == PID_PATTERN) {   // pattern P1..P8: a program change for the engine
          if (q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue)
            midiIn_.push_back({off, 0xC0, (uint8_t)std::lround(std::max(0.0, std::min(1.0, v)) * (NPAT - 1)), 0});
          continue;
        }
        int cc = id == PID_KNOB ? 7 : (id >= PID_CC0 && id < PID_CC0 + NP) ? 20 + (int)(id - PID_CC0) : -1;
        if (cc < 0) continue;
        if (q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
          // Hosts send every parameter's value when a project opens or the plug-in starts (0 for
          // these hidden ones). That is not the BeatStep moving: it used to write 0 on all the
          // knobs of the selected track (the kick: level 0, length 0 = silent). So the first
          // value only sets the reference, and only real changes go on as CCs.
          int k = cc == 7 ? NP : cc - 20, iv = (int)std::lround(std::max(0.0, std::min(1.0, v)) * 127);
          if (lastCc_[k] < 0 || iv == lastCc_[k]) { lastCc_[k] = iv; continue; }
          lastCc_[k] = iv;
          midiIn_.push_back({off, 0xB0, (uint8_t)cc, (uint8_t)iv});
        }
      }
    }
    if (data.inputEvents) {
      int32 n = data.inputEvents->getEventCount();
      for (int32 i = 0; i < n; i++) {
        Steinberg::Vst::Event e{};
        if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
        if (e.type == Steinberg::Vst::Event::kNoteOnEvent && e.noteOn.pitch >= 0 && e.noteOn.pitch < 128) {
          uint8_t vel = (uint8_t)std::max(1, std::min(127, (int)std::lround(e.noteOn.velocity * 127)));
          midiIn_.push_back({e.sampleOffset, (uint8_t)(0x90 | (e.noteOn.channel & 15)), (uint8_t)e.noteOn.pitch, vel});
        }
      }
    }
    if (data.numSamples <= 0 || data.numOutputs < 1 || !data.outputs[0].channelBuffers32) return kResultOk;
    const int frames = data.numSamples;

    Transport tr;
    tr.sampleRate = sr_;
    if (const ProcessContext* c = data.processContext) {
      tr.playing = (c->state & ProcessContext::kPlaying) != 0;
      tr.ppqValid = (c->state & ProcessContext::kProjectTimeMusicValid) != 0;
      tr.ppq = c->projectTimeMusic;
      if (c->state & ProcessContext::kTempoValid) tr.tempo = c->tempo;
    }
    float* oL = data.outputs[0].channelBuffers32[0];
    float* oR = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : oL;
    const float* iL = nullptr;
    const float* iR = nullptr;
    if (data.numInputs > 0 && data.inputs[0].channelBuffers32 && data.inputs[0].numChannels > 0) {
      iL = data.inputs[0].channelBuffers32[0];
      iR = data.inputs[0].numChannels > 1 ? data.inputs[0].channelBuffers32[1] : iL;
    }
    std::stable_sort(midiIn_.begin(), midiIn_.end(), [](const MidiIn& a, const MidiIn& b) { return a.offset < b.offset; });
    float* outR = oR != oL ? oR : scratch(frames);
    engine_->process(tr, midiIn_.data(), (int)midiIn_.size(), iL, iR, oL, outR, frames, &midiOut_);
    data.outputs[0].silenceFlags = 0;

    if (data.outputEvents && !midiOut_.empty()) {
      std::stable_sort(midiOut_.begin(), midiOut_.end(), [](const MidiOut& a, const MidiOut& b) { return a.offset < b.offset; });
      for (const MidiOut& m : midiOut_) {
        Steinberg::Vst::Event e{};
        e.busIndex = 0;
        e.sampleOffset = std::max(0, std::min(frames - 1, m.offset));
        int type = m.status & 0xF0;
        if (type == 0x90) {
          e.type = Steinberg::Vst::Event::kNoteOnEvent;
          e.noteOn.channel = m.status & 15;
          e.noteOn.pitch = m.d1;
          e.noteOn.velocity = m.d2 / 127.f;
          e.noteOn.noteId = -1;
        } else {
          e.type = Steinberg::Vst::Event::kNoteOffEvent;
          e.noteOff.channel = m.status & 15;
          e.noteOff.pitch = m.d1;
          e.noteOff.velocity = 0;
          e.noteOff.noteId = -1;
        }
        data.outputEvents->addEvent(e);
      }
    }
    return kResultOk;
  }

  static FUnknown* create(void*) { return (IAudioProcessor*)new Proc(); }

 private:
  float* scratch(int n) {
    if ((int)scratch_.size() < n) scratch_.assign(n, 0.f);
    return scratch_.data();
  }
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<Hub> hub_;
  std::vector<MidiIn> midiIn_;
  std::vector<MidiOut> midiOut_;
  std::vector<float> scratch_;
  int lastCc_[NP + 1] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};   // encoders + big knob: last value (-1 = none yet)
  double sr_ = 48000;
  int maxBlock_ = 1024;
};

//------------------------------------------------------------------------ controller
class Ctrl : public EditControllerEx1, public IMidiMapping {
 public:
  tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE {
    tresult r = EditControllerEx1::initialize(context);
    if (r != kResultOk) return r;
    auto* open = new StringListParameter(STR16("Apri pannello"), PID_OPEN);
    open->appendString(STR16("-"));
    open->appendString(STR16("Apri"));
    parameters.addParameter(open);
    for (int k = 0; k < NP; k++) {
      char name[32];
      std::snprintf(name, sizeof name, "Encoder %d", k + 1);
      Steinberg::Vst::String128 w{};
      for (int i = 0; name[i] && i < 127; i++) w[i] = (Steinberg::char16)name[i];
      parameters.addParameter(w, nullptr, 0, 0, ParameterInfo::kIsHidden, PID_CC0 + k);
    }
    parameters.addParameter(STR16("Pattern (manopola grande)"), nullptr, 0, 0, ParameterInfo::kIsHidden, PID_KNOB);
    // "Pattern" P1..P8: what the host and MIDI Program Change use
    auto* pat = new StringListParameter(STR16("Pattern"), PID_PATTERN, nullptr,
                                        ParameterInfo::kCanAutomate | ParameterInfo::kIsList | ParameterInfo::kIsProgramChange);
    for (int i = 0; i < NPAT; i++) {
      char name[8];
      std::snprintf(name, sizeof name, "P%d", i + 1);
      Steinberg::Vst::String128 w{};
      for (int c = 0; name[c] && c < 7; c++) w[c] = (Steinberg::char16)name[c];
      pat->appendString(w);
    }
    parameters.addParameter(pat);
    return kResultOk;
  }

  tresult PLUGIN_API notify(IMessage* msg) SMTG_OVERRIDE {
    if (msg && FIDStringsEqual(msg->getMessageID(), "p16port")) {
      int64 p = 0;
      if (msg->getAttributes()->getInt("port", p) == kResultOk) port_ = (int)p;
      return kResultOk;
    }
    return EditControllerEx1::notify(msg);
  }

  tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) SMTG_OVERRIDE {
    if (tag == PID_OPEN) {
      bool on = value >= 0.5;
      if (on && !openWas_) openPage();
      openWas_ = on;
    }
    return EditControllerEx1::setParamNormalized(tag, value);
  }

  // the BeatStep encoders: CC 20..35 on any channel -> hidden parameters
  tresult PLUGIN_API getMidiControllerAssignment(int32 busIndex, int16 /*channel*/, CtrlNumber cc,
                                                 ParamID& id) SMTG_OVERRIDE {
    if (busIndex != 0) return kResultFalse;
    if (cc == 7) { id = PID_KNOB; return kResultTrue; }   // the big knob: pattern
    if (cc == kCtrlProgramChange) { id = PID_PATTERN; return kResultTrue; }   // Program Change 0..7 = P1..P8
    if (cc < 20 || cc >= 20 + NP) return kResultFalse;
    id = PID_CC0 + (cc - 20);
    return kResultTrue;
  }

  OBJ_METHODS(Ctrl, EditControllerEx1)
  DEFINE_INTERFACES
    DEF_INTERFACE(IMidiMapping)
  END_DEFINE_INTERFACES(EditControllerEx1)
  REFCOUNT_METHODS(EditControllerEx1)

  static FUnknown* create(void*) { return (IEditController*)new Ctrl(); }

 private:
  void openPage() {
    int port = port_ > 0 ? port_ : 8092;
#ifdef _WIN32
    wchar_t url[64];
    swprintf(url, 64, L"http://127.0.0.1:%d/", port);
    ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    char cmd[96];
    std::snprintf(cmd, sizeof cmd, "open http://127.0.0.1:%d/ &", port);
    int r = std::system(cmd);
    (void)r;
#else
    (void)port;
#endif
  }
  int port_ = 0;
  bool openWas_ = false;
};

}  // namespace passo

//------------------------------------------------------------------------ factory
using namespace passo;

BEGIN_FACTORY_DEF("Antonio Zuccon Ghiotto", "https://github.com/superzuc", "mailto:antonio.zucconghiotto@gmail.com")

DEF_CLASS2(INLINE_UID_FROM_FUID(kProcUID), PClassInfo::kManyInstances, kVstAudioEffectClass, "PASSO-16",
           Vst::kDistributable, "Instrument|Drum|Sampler", PASSO_VERSION_STR, kVstVersionString, Proc::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(kCtrlUID), PClassInfo::kManyInstances, kVstComponentControllerClass,
           "PASSO-16 Controller", 0, "", PASSO_VERSION_STR, kVstVersionString, Ctrl::create)

END_FACTORY
