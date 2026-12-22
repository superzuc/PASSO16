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
#include "base/source/fstring.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstchannelcontextinfo.h"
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

enum : ParamID { PID_OPEN = 0, PID_CC0 = 100, PID_KNOB = 200, PID_PATTERN = 300, PID_BANK = 301, PID_AT = 302 };   // PID_CC0 + k = encoder k (CC 20 + k), PID_KNOB = big knob (CC 7); hidden
// PID_PATTERN: "Pattern" P1..P128, set by the host (automation, a script like the GL-8 bridge in
// REAPER) or by a MIDI Program Change 0..127. Like the knob: while it plays the change waits for
// the end of the loop. A pattern that does not exist is ignored.
// PID_BANK: "Banca", 0 = Interna, then the folders of Documenti/PASSO-16/banche A..Z (the order
// of the page). Set by the host (the GL-8 bridge in REAPER, automation): the bank is read in the
// background and goes in at the end of the loop (right away when stopped). The plug-in writes it
// back when the bank changes from the page, so the host always shows the one in use.
// PID_AT: "GL-8 quando", for the scaletta of GL-8 in REAPER: the 16th note of the project (value *
// 2^20, exact even as a float) on which the next Pattern / Banca has to come in, whatever step the
// pattern is on. 0 = at the end of the loop. Set before them.
constexpr double kAtScale = 1048576.0;
constexpr int kBankSteps = 63;   // 64 banks: Interna + 63 folders
constexpr int kPatSteps = NPAT - 1;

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
        msg->getAttributes()->setInt("inst", hub_->instance());
        sendMessage(msg);
      }
    }
    return r;
  }

  // the controller tells the track's name (shown in the page, and in the list of the PASSO-16)
  tresult PLUGIN_API notify(IMessage* msg) SMTG_OVERRIDE {
    if (msg && FIDStringsEqual(msg->getMessageID(), "p16name")) {
      const void* data = nullptr;
      uint32 size = 0;
      if (hub_ && msg->getAttributes()->getBinary("name", data, size) == kResultOk && data)
        hub_->setTrackName(std::string((const char*)data, size));
      return kResultOk;
    }
    return AudioEffect::notify(msg);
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
    startedAt_ = Engine::now();   // the host may send its parameters again after a project load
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
      for (int32 i = 0; i < n; i++) {   // "when" first: the pattern / bank of this block needs it
        IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
        int32 off;
        ParamValue v;
        if (q && q->getParameterId() == PID_AT && q->getPointCount() > 0 &&
            q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
          long long k = std::llround(std::max(0.0, std::min(1.0, v)) * kAtScale);
          engine_->setChangeAt(k > 0 ? k : -1);
        }
      }
      for (int32 i = 0; i < n; i++) {
        IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
        if (!q) continue;
        ParamID id = q->getParameterId();
        int32 off;
        ParamValue v;
        if (id == PID_BANK) {
          // Hosts send every parameter when a project opens (the default, 0 = Interna): that is
          // not a choice, and it would throw away the kit the project just loaded. So only after
          // the first second, and only a different bank.
          if (q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) {
            int idx = (int)std::lround(std::max(0.0, std::min(1.0, v)) * kBankSteps);
            if (Engine::now() - startedAt_ > 1.0 && idx != hub_->bankIndex()) hub_->requestBank(idx, engine_->changeAt());
          }
          continue;
        }
        if (id == PID_PATTERN) {   // pattern P1..P128: a program change for the engine
          if (q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue)
            midiIn_.push_back({off, 0xC0, (uint8_t)std::lround(std::max(0.0, std::min(1.0, v)) * kPatSteps), 0});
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

    // the bank in use back to the host's "Banca" (it changed from the page, or the project loaded one)
    uint32_t bs = hub_->bankSeq();
    if (bs != bankSeqSent_ && data.outputParameterChanges) {
      int bi = hub_->bankIndex();
      if (bi >= 0 && bi <= kBankSteps) {
        int32 idx = 0;
        if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(PID_BANK, idx)) {
          int32 pi = 0;
          q->addPoint(0, (double)bi / kBankSteps, pi);
        }
      }
      bankSeqSent_ = bs;
    }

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
  double startedAt_ = Engine::now();
  uint32_t bankSeqSent_ = 0xFFFFFFFF;
  int lastCc_[NP + 1] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};   // encoders + big knob: last value (-1 = none yet)
  double sr_ = 48000;
  int maxBlock_ = 1024;
};

//------------------------------------------------------------------------ controller
class Ctrl : public EditControllerEx1, public IMidiMapping, public ChannelContext::IInfoListener {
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
    // "Pattern" P1..P128: what the host and MIDI Program Change use (names: getParamStringByValue)
    parameters.addParameter(STR16("Pattern"), nullptr, kPatSteps, 0,
                            ParameterInfo::kCanAutomate | ParameterInfo::kIsList | ParameterInfo::kIsProgramChange, PID_PATTERN);
    // "Banca": what the GL-8 bridge sets; its value shows the bank's name (getParamStringByValue)
    parameters.addParameter(STR16("Banca"), nullptr, kBankSteps, 0, ParameterInfo::kCanAutomate, PID_BANK);
    parameters.addParameter(STR16("GL-8 quando"), nullptr, 0, 0, ParameterInfo::kCanAutomate, PID_AT);
    return kResultOk;
  }

  // "Banca" shows the name of the bank, "Pattern" the number and the name of the pattern ("P9 ·
  // Strofa"). The GL-8 bridge in REAPER reads both lists this way
  // (TrackFX_FormatParamValueNormalized). "—" past the last one.
  tresult PLUGIN_API getParamStringByValue(ParamID tag, ParamValue v, String128 string) SMTG_OVERRIDE {
    if (tag != PID_BANK && tag != PID_PATTERN) return EditControllerEx1::getParamStringByValue(tag, v, string);
    const int steps = tag == PID_BANK ? kBankSteps : kPatSteps;
    int idx = (int)std::lround(std::max(0.0, std::min(1.0, v)) * steps);
    auto names = tag == PID_BANK ? Hub::bankNames() : Hub::patternNames(inst_ > 0 ? inst_ : 1);
    std::string n = idx < (int)names.size() ? names[(size_t)idx] : std::string("\xE2\x80\x94");
    toUtf16(n, string);
    return kResultOk;
  }
  static void toUtf16(const std::string& n, String128 string) {
    std::memset(string, 0, sizeof(String128));
    int o = 0;
    for (size_t i = 0; i < n.size() && o < 127;) {
      unsigned char c = (unsigned char)n[i];
      uint32_t cp = c;
      int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
      if (extra) cp = c & (0x3F >> extra);
      for (int k = 1; k <= extra && i + k < n.size(); k++) cp = (cp << 6) | ((unsigned char)n[i + k] & 0x3F);
      i += 1 + extra;
      if (cp >= 0x10000) {
        if (o >= 126) break;
        cp -= 0x10000;
        string[o++] = (char16)(0xD800 + (cp >> 10));
        string[o++] = (char16)(0xDC00 + (cp & 0x3FF));
      } else {
        string[o++] = (char16)cp;
      }
    }
  }

  tresult PLUGIN_API notify(IMessage* msg) SMTG_OVERRIDE {
    if (msg && FIDStringsEqual(msg->getMessageID(), "p16port")) {
      int64 p = 0;
      if (msg->getAttributes()->getInt("port", p) == kResultOk) port_ = (int)p;
      if (msg->getAttributes()->getInt("inst", p) == kResultOk) inst_ = (int)p;
      sendName();   // the name may have come before the connection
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
    if (cc == kCtrlProgramChange) { id = PID_PATTERN; return kResultTrue; }   // Program Change 0..127 = P1..P128
    if (cc < 20 || cc >= 20 + NP) return kResultFalse;
    id = PID_CC0 + (cc - 20);
    return kResultTrue;
  }

  // the host tells the track: its name goes to the processor (the page shows it)
  tresult PLUGIN_API setChannelContextInfos(IAttributeList* list) SMTG_OVERRIDE {
    if (!list) return kResultFalse;
    String128 name{};
    if (list->getString(ChannelContext::kChannelNameKey, name, sizeof(name)) == kResultTrue) {
      String s(name);
      s.toMultiByte(kCP_Utf8);
      trackName_ = s.text8() ? s.text8() : "";
      sendName();
    }
    return kResultTrue;
  }

  OBJ_METHODS(Ctrl, EditControllerEx1)
  DEFINE_INTERFACES
    DEF_INTERFACE(IMidiMapping)
    DEF_INTERFACE(ChannelContext::IInfoListener)
  END_DEFINE_INTERFACES(EditControllerEx1)
  REFCOUNT_METHODS(EditControllerEx1)

  static FUnknown* create(void*) { return (IEditController*)new Ctrl(); }

 private:
  void sendName() {
    if (trackName_.empty()) return;
    if (IPtr<IMessage> msg = owned(allocateMessage())) {
      msg->setMessageID("p16name");
      msg->getAttributes()->setBinary("name", trackName_.data(), (uint32)trackName_.size());
      sendMessage(msg);
    }
  }
  void openPage() {
    int port = port_ > 0 ? port_ : 8092;
#ifdef _WIN32
    wchar_t url[64];
    swprintf(url, 64, L"http://127.0.0.1:%d/%d/", port, inst_ > 0 ? inst_ : 1);
    ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    char cmd[96];
    std::snprintf(cmd, sizeof cmd, "open http://127.0.0.1:%d/%d/ &", port, inst_ > 0 ? inst_ : 1);
    int r = std::system(cmd);
    (void)r;
#else
    (void)port;
#endif
  }
  int port_ = 0, inst_ = 0;
  std::string trackName_;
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
