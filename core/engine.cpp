#include "engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace passo {

namespace {
constexpr double PI = 3.141592653589793;
inline int64_t floorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
inline int mod(int64_t a, int b) { int64_t r = a % b; return (int)(r < 0 ? r + b : r); }
inline double cutHz(int v) { return 30.0 * std::pow(600.0, v / 127.0); }
}  // namespace

double Engine::now() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

Engine::Engine() {
  for (int i = 0; i < 3; i++) demoModel(models.raw(i));
  for (int t = 0; t < NT; t++) {
    slot_[t] = builtinSample(t);
    sampleFrames[t] = slot_[t]->frames();
    noteOffLeft_[t] = 0;
  }
}

void Engine::prepare(double sr, int maxBlock) {
  sr_ = sr > 0 ? sr : 48000;
  maxBlock_ = std::max(64, maxBlock);
  for (auto* b : {&busL_, &busR_, &dlyL_, &dlyR_, &rvbL_, &rvbR_}) b->assign(maxBlock_, 0.f);
  delay_.prepare(sr_);
  reverb_.prepare(sr_);
  retired_.reserve(128);
  preL_.assign((size_t)(sr_ * 0.05) + 2, 0.f);
  preR_.assign(preL_.size(), 0.f);
  hitsBlock_.reserve(1024);
  for (auto& vv : voice_) for (auto& v : vv) v.active = false;
  wasRolling_ = false;
}

void Engine::startVoice(int t, const Trig* trig, float vel, const Model& m, int a, int b) {
  const Sample* s = slot_[t];
  const bool region = a >= 0;
  // round-robin: the main sound and the alternatives take turns (or one at random)
  if (m.trk[t].rrMode && !region) {
    const Sample* pick[NRR + 1];
    int n = 0;
    pick[n++] = s;
    for (int i = 0; i < NRR; i++) if (rr_[t][i]) pick[n++] = rr_[t][i];
    if (n > 1) s = pick[m.trk[t].rrMode == 2 ? (int)(rand01() * n) % n : rrPos_[t]++ % n];
  }
  if (!s || s->frames() < 2) return;
  // choke group: this hit silences the other tracks of the same group (4 ms fade)
  if (int g = region ? 0 : m.trk[t].choke)
    for (int u = 0; u < NT; u++)
      if (u != t && m.trk[u].choke == g && voice_[u][0].active) {
        voice_[u][1] = voice_[u][0];
        voice_[u][1].fadeStep = (float)(1.0 / (sr_ * 0.004));
        voice_[u][0].active = false;
      }
  Voice& cur = voice_[t][0];
  if (cur.active) {   // mono track: the old note fades out in 4 ms
    voice_[t][1] = cur;
    voice_[t][1].fadeStep = (float)(1.0 / (sr_ * 0.004));
  }
  Voice v;
  v.active = true;
  v.s = s;
  if (trig) { v.locks.lockMask = trig->lockMask; std::memcpy(v.locks.lock, trig->lock, sizeof v.locks.lock); }
  auto P = [&](int k) { return eff(v, m, t, k); };
  double rate = std::pow(2.0, P(P_TUNE) / 12.0) * s->sr / sr_;
  int n = kSlices[std::max(0, std::min(5, P(P_SLICES)))];
  int si = std::min(P(P_SLICE), n - 1);
  double fr = s->frames(), sd = fr / n, s0 = si * sd;
  double off = s0 + sd * P(P_START) / 128.0, rest = s0 + sd - off;
  double len = P(P_LEN) >= 127 ? rest : rest * P(P_LEN) / 127.0;
  if (len < 2) len = 2;
  v.rev = P(P_REV) > 0;
  v.start = off;
  v.end = std::min(fr, off + len);
  v.pos = v.rev ? v.end - 1 : off;
  v.inc = v.rev ? -rate : rate;
  double atk = std::pow(P(P_ATK) / 127.0, 2) * 1.5 + 0.002;
  v.atkN = std::max(1, (int)(atk * sr_));
  v.atkPos = 0;
  v.env = 0;
  int dec = P(P_DEC);
  v.hold = dec >= 127;
  if (!v.hold) {
    double d = 0.01 + std::pow(dec / 127.0, 2) * 4.0;
    v.decCoef = (float)std::exp(-1.0 / (d / 4.0 * sr_));
    v.life = (int64_t)((atk + d * 1.4) * sr_);
  } else {
    v.life = -1;
  }
  v.fade = 1;
  v.fadeStep = 0;
  v.vel = vel;
  v.filt.reset();
  if (region) {   // sampler preview: frames a..b as they are
    double fr = s->frames();
    v.start = std::min((double)a, fr - 2);
    v.end = std::min(fr, std::max(v.start + 2, (double)b));
    v.rev = false;
    v.pos = v.start;
    v.inc = s->sr / sr_;
    v.atkN = std::max(1, (int)(0.001 * sr_));
    v.hold = true;
    v.life = -1;
    v.raw = true;
  }
  cur = v;
  hits.fetch_or(1u << t, std::memory_order_relaxed);
  ledHits.fetch_or(1u << t, std::memory_order_relaxed);
}

void Engine::renderVoice(Voice& v, int t, const Model& m, float* L, float* R, int from, int to) {
  if (!v.active || from >= to) return;
  const Sample& s = *v.s;
  const int fr = s.frames();
  const bool st = s.stereo();
  // level: 100 = 0 dB, 127 = +6 dB, 0 = silence
  const int lv = eff(v, m, t, P_LEVEL);
  const float lvGain = lv <= 100 ? (lv / 100.f) * (lv / 100.f) : std::pow(10.f, 6.f / 20.f * (lv - 100) / 27.f);
  const bool raw = v.raw;
  const float level = raw ? v.vel : lvGain * (eff(v, m, t, P_VEL) / 100.f) * v.vel;   // velocity 100 = as it is
  // saturation: tanh drive, normalised so a full-scale peak stays at full scale
  const int dv = raw ? 0 : eff(v, m, t, P_DRIVE);
  const float drive = 1.f + 15.f * (dv / 127.f) * (dv / 127.f), driveNorm = 1.f / std::tanh(drive);
  const float pan = std::max(-1.f, std::min(1.f, eff(v, m, t, P_PAN) / 64.f));
  float gL, gR;
  if (raw) gL = gR = 1.f;
  else if (st) { gL = pan <= 0 ? 1.f : 1.f - pan; gR = pan >= 0 ? 1.f : 1.f + pan; }
  else {
    double a = (pan + 1) * PI / 4;
    gL = (float)std::min(1.0, std::cos(a) * 1.41421356);
    gR = (float)std::min(1.0, std::sin(a) * 1.41421356);
  }
  const int cut = eff(v, m, t, P_CUT), res = eff(v, m, t, P_RES), ft = eff(v, m, t, P_FTYPE);
  const bool useFilter = !raw && !(ft == 0 && cut >= 127 && res == 0);
  if (useFilter && (cut != v.lastCut || res != v.lastRes || ft != v.lastType)) {
    v.filt.set(cutHz(cut), 0.5 + res / 127.0 * 18.0, sr_, ft);
    v.lastCut = cut; v.lastRes = res; v.lastType = ft;
  }
  const float dly = raw ? 0.f : eff(v, m, t, P_DLY) / 127.f, rvb = raw ? 0.f : eff(v, m, t, P_RVB) / 127.f;
  const double edgeN = sr_ * 0.002, ainc = std::fabs(v.inc);
  for (int i = from; i < to; i++) {
    double p = v.pos;
    if (v.rev ? p < v.start : p >= v.end) { v.active = false; break; }
    int i0 = (int)p;
    if (i0 >= fr - 1) i0 = fr - 2;
    if (i0 < 0) i0 = 0;
    float f = (float)(p - i0);
    float l = s.L[i0] + (s.L[i0 + 1] - s.L[i0]) * f;
    float r = st ? s.R[i0] + (s.R[i0 + 1] - s.R[i0]) * f : l;
    v.pos += v.inc;
    double dist = (v.rev ? p - v.start : v.end - p) / ainc;
    float edge = dist < edgeN ? (float)(dist / edgeN) : 1.f;
    if (v.atkPos < v.atkN) v.env = (float)v.atkPos++ / v.atkN;
    else if (!v.hold) v.env = (v.atkPos == v.atkN ? (v.atkPos++, 1.f) : v.env * v.decCoef);
    else v.env = 1.f;
    if (v.life > 0 && --v.life == 0) { v.active = false; break; }
    if (v.fadeStep > 0) { v.fade -= v.fadeStep; if (v.fade <= 0) { v.active = false; break; } }
    float g = v.env * level * v.fade * edge;
    if (useFilter) {
      l = v.filt.run(0, l);
      r = st ? v.filt.run(1, r) : l;
    }
    if (dv > 0) {
      l = std::tanh(l * drive) * driveNorm;
      r = st ? std::tanh(r * drive) * driveNorm : l;
    }
    float ol = l * g * gL, orr = r * g * gR;
    L[i] += ol; R[i] += orr;
    dlyL_[i] += ol * dly; dlyR_[i] += orr * dly;
    rvbL_[i] += ol * rvb; rvbR_[i] += orr * rvb;
  }
}

void Engine::scheduleStep(int step, int offset, const Model& m, std::vector<MidiOut>* midiOut, double spp) {
  const Pattern& P = m.pat[cur_];
  const bool solo = anySolo(m);
  for (int t = 0; t < NT; t++) {
    const Trig& g = P.tr[t][step];
    if (!g.on) continue;
    uint64_t bit = 1ull << step;
    if (skip_[t] & bit) { skip_[t] &= ~bit; continue; }
    if (wasSilent_ || !audible(m, t, solo)) continue;
    if (!condPasses(g.cond, loop_, m.fill != 0)) continue;
    if (g.prob < 100 && rand01() * 100 >= g.prob) continue;
    hitsBlock_.push_back({offset, t, g, 1.f, true});
    const Track& k = m.trk[t];
    if (k.midiCh && midiOut) {
      uint8_t ch = (uint8_t)((k.midiCh - 1) & 15);
      int tune = g.locked(P_TUNE) ? g.lock[P_TUNE] : k.p[P_TUNE];
      int vel = (g.locked(P_VEL) ? g.lock[P_VEL] : k.p[P_VEL]);
      uint8_t note = (uint8_t)std::max(0, std::min(127, k.midiNote + tune));
      if (noteOffLeft_[t] > 0) { midiOut->push_back({offset, (uint8_t)(0x80 | noteOffMsg_[t][0]), noteOffMsg_[t][1], 0}); }
      midiOut->push_back({offset, (uint8_t)(0x90 | ch), note, (uint8_t)std::max(1, std::min(127, vel))});
      noteOffLeft_[t] = offset + std::max(1, (int)(0.25 / spp * 0.9));
      noteOffMsg_[t][0] = ch;
      noteOffMsg_[t][1] = note;
    }
  }
}

void Engine::queue(int r, bool roll) {
  queuedAt_ = -1;
  if (roll) queued_ = r == cur_ ? -1 : r;
  else { cur_ = r; queued_ = -1; }
}

void Engine::process(const Transport& tr, const MidiIn* midi, int nMidi, const float* inL, const float* inR,
                     float* outL, float* outR, int n, std::vector<MidiOut>* midiOut) {
  lastProcess.store(now(), std::memory_order_relaxed);
  models.update();
  const Model& m = models.front();
  if (n > (int)busL_.size()) for (auto* b : {&busL_, &busR_, &dlyL_, &dlyR_, &rvbL_, &rvbR_}) b->assign(n, 0.f);
  const double tempoV = tr.tempo > 1 ? tr.tempo : 120;
  tempo.store(tempoV, std::memory_order_relaxed);
  hitsBlock_.clear();
  if (const bool sl = silent.load(std::memory_order_relaxed); sl != wasSilent_) {
    wasSilent_ = sl;
    if (sl)
      for (auto& vv : voice_)
        for (auto& v : vv)
          if (v.active && v.fadeStep <= 0) v.fadeStep = (float)(1.0 / (sr_ * 0.010));
  }

  // commands from the hub
  Cmd c;
  while (cmds.pop(c)) {
    switch (c.type) {
      case Cmd::HIT: hitsBlock_.push_back({0, c.t, Trig(), c.vel, false, c.a, c.b}); break;
      case Cmd::SAMPLE: {
        const Sample* old = slot_[c.t];
        slot_[c.t] = c.sample ? c.sample : builtinSample(c.t);
        sampleFrames[c.t] = slot_[c.t]->frames();
        retire(old);
        break;
      }
      case Cmd::KIT_ARM: kitArmed_ = true; kitAt_ = c.at; break;
      case Cmd::RR:
        if (c.idx >= 0 && c.idx < NRR) { retire(rr_[c.t][c.idx]); rr_[c.t][c.idx] = c.sample; }
        else delete c.sample;
        break;
      case Cmd::REC_START:
        if (recL_) { Event e{Event::REC_DONE}; e.recL = recL_; e.recR = recR_; e.v = 0; events.push(e); }
        recL_ = c.recL; recR_ = c.recR; recCap_ = c.recCap; recPos_ = 0; recSrc_ = c.recSrc;
        recThr_ = c.thr;
        recArmed_ = c.thr > 0;
        preN_ = std::max(0, std::min(c.pre, (int)preL_.size() - 1));
        preW_ = 0;
        std::fill(preL_.begin(), preL_.end(), 0.f);
        std::fill(preR_.begin(), preR_.end(), 0.f);
        recFrames = 0;
        recArmed = recArmed_;
        recording = true;
        break;
      case Cmd::REC_STOP:
        if (recL_) {
          Event e{Event::REC_DONE};
          e.recL = recL_; e.recR = recR_; e.v = recPos_; e.t = (int)sr_;
          events.push(e);
          recL_ = recR_ = nullptr;
        }
        recArmed_ = false;
        recArmed = false;
        recording = false;
        break;
    }
  }
  // samples that were replaced go back to the hub once no voice plays them
  for (size_t i = 0; i < retired_.size();) {
    bool used = false;
    for (auto& vv : voice_) for (auto& v : vv) if (v.active && v.s == retired_[i]) used = true;
    if (!used) {
      Event e{Event::FREE_SAMPLE};
      e.sample = retired_[i];
      if (events.push(e)) { retired_[i] = retired_.back(); retired_.pop_back(); continue; }
    }
    i++;
  }

  // a pattern taken away (Elimina, undo, another project)
  if (cur_ >= m.npat) cur_ = m.npat - 1;
  if (queued_ >= m.npat) queued_ = queuedAt_ = -1;

  // pattern asked by the page
  if (m.reqSeq != seenReq_) {
    seenReq_ = m.reqSeq;
    int r = std::max(0, std::min(m.npat - 1, m.reqPattern));
    queue(r, wasRolling_ && !m.reqNow);
  }

  // clock: the host's when it plays, else our own if "play interno" is on
  const bool host = tr.playing && tr.ppqValid;
  hostPlaying.store(tr.playing, std::memory_order_relaxed);
  const bool roll = host || (!tr.playing && m.internalPlay);
  const double spp = tempoV / 60.0 / sr_;   // quarter notes per sample
  double ppq0 = 0;
  if (roll) {
    if (host) ppq0 = tr.ppq;
    else { if (!wasRolling_) intPpq_ = 0; ppq0 = intPpq_; }
    bool resync = !wasRolling_ || std::fabs(ppq0 - expectPpq_) > 0.01;
    if (resync) {
      int len = m.pat[cur_].len;
      nextAbs_ = (int64_t)std::ceil(ppq0 * 4 - 1e-7);
      curStep_ = mod(nextAbs_, len);
      loop_ = floorDiv(nextAbs_, len);
      std::memset(skip_, 0, sizeof skip_);
    }
  } else if (wasRolling_) {
    playStep = -1;
    if (queued_ >= 0) { cur_ = queued_; queued_ = queuedAt_ = -1; }
  }
  if (roll && at_ >= 0 && nextAbs_ - at_ > 16) at_ = -1;   // long gone: not for the next request

  // MIDI in: notes 36..51 play the tracks, CC 20..35 are the 16 knobs of the selected track
  for (int i = 0; i < nMidi; i++) {
    const MidiIn& e = midi[i];
    int type = e.status & 0xF0;
    int off = std::max(0, std::min(n - 1, e.offset));
    const int ch = e.status & 0x0F;
    if (type == 0x90 && e.d2 > 0 && e.d1 >= 36 && e.d1 < 36 + NT && ch >= 1 && ch <= 3) {
      // pads on channel 2/3/4: select, mute, solo (no sound)
      padMode.store(ch, std::memory_order_relaxed);
      Event ev{ch == 1 ? Event::PAD_SELECT : ch == 2 ? Event::PAD_MUTE : Event::PAD_SOLO};
      ev.t = e.d1 - 36;
      events.push(ev);
    } else if (type == 0xC0) {
      // pattern from the host ("Pattern" parameter / Program Change): straight to that one, while
      // playing at the end of the loop. The knob zone is forgotten, so the knob works again after
      // (a pattern that does not exist: ignored)
      int r = e.d1;
      if (r >= m.npat) continue;
      patZone_ = -1;
      queue(r, roll);
      if (queued_ >= 0) queuedAt_ = at_;     // the scaletta of GL-8: exactly on that bar
    } else if (type == 0xB0 && e.d1 == 7) {
      // big knob: a zone for each pattern; while playing the change waits for the end of the loop
      int zone = std::min(m.npat - 1, e.d2 * m.npat / 128);
      if (zone != patZone_) {
        patZone_ = zone;
        queue(zone, roll);
      }
    } else if (type == 0x90 && e.d2 > 0 && e.d1 >= 36 && e.d1 < 36 + NT) {
      padMode.store(0, std::memory_order_relaxed);
      int t = e.d1 - 36;
      if (m.padSelect && t != m.selT) {   // the encoders follow the pad you play
        Event ev{Event::PAD_FOLLOW};
        ev.t = t;
        events.push(ev);
      }
      hitsBlock_.push_back({off, t, Trig(), e.d2 / 127.f, false});
      if (m.recLive && roll) {
        double at = ppq0 + off * spp;
        int64_t nearest = (int64_t)std::llround(at * 4);
        int64_t delta = nearest - nextAbs_;
        int len = m.pat[cur_].len;
        int s = mod(curStep_ + delta, len);
        if (delta >= 0) skip_[t] |= 1ull << s;
        Event ev{Event::REC_TRIG};
        ev.t = t; ev.s = s; ev.pat = cur_; ev.v = e.d2;
        events.push(ev);
      }
    } else if (type == 0xB0 && e.d1 >= 20 && e.d1 < 20 + NP) {
      int k = e.d1 - 20;
      Event ev{Event::CC_PARAM};
      ev.k = k;
      ev.v = kParams[k].min + (int)std::lround((kParams[k].max - kParams[k].min) * e.d2 / 127.0);
      ev.t = m.selT; ev.s = m.selS; ev.pat = cur_;
      events.push(ev);
    }
  }

  // steps that fall in this block
  if (roll) {
    const double ppq1 = ppq0 + n * spp;
    for (int guard = 0; guard < 4096; guard++) {
      double t = nextAbs_ / 4.0 + ((nextAbs_ & 1) ? (m.swing - 50) / 50.0 * 0.25 : 0.0);
      if (t >= ppq1) break;
      // a pattern asked for this very 16th: it starts here from its first step, whatever the other
      // one was doing (asked a moment late: it comes in where it would be by now)
      if (queued_ >= 0 && queuedAt_ >= 0 && nextAbs_ >= queuedAt_) {
        cur_ = queued_;
        curStep_ = mod(nextAbs_ - queuedAt_, m.pat[cur_].len);
        loop_ = 0;
        queued_ = queuedAt_ = -1;
        std::memset(skip_, 0, sizeof skip_);
      }
      int len = m.pat[cur_].len;
      if (curStep_ >= len) { curStep_ = 0; loop_++; }
      int off = std::max(0, std::min(n - 1, (int)std::floor((t - ppq0) / spp)));
      scheduleStep(curStep_, off, m, midiOut, spp);
      // a new bank: the hub puts it in during the last step, so the loop (or the bar it was asked
      // for) starts with it
      if (kitArmed_ && (kitAt_ >= 0 ? nextAbs_ >= kitAt_ - 1 : curStep_ == len - 1)) {
        Event ev{Event::KIT_GO};
        if (events.push(ev)) kitArmed_ = false;
      }
      playStep.store(curStep_, std::memory_order_relaxed);
      nextAbs_++;
      if (++curStep_ >= len) {
        curStep_ = 0;
        loop_++;
        std::memset(skip_, 0, sizeof skip_);
        if (queued_ >= 0 && queuedAt_ < 0) { cur_ = queued_; queued_ = -1; loop_ = 0; }
      }
    }
    expectPpq_ = ppq1;
    if (!host) intPpq_ = ppq1;
  }
  if (kitArmed_ && !roll) {   // stopped: right away
    Event ev{Event::KIT_GO};
    if (events.push(ev)) kitArmed_ = false;
  }
  wasRolling_ = roll;
  rolling.store(roll, std::memory_order_relaxed);
  curPattern.store(cur_, std::memory_order_relaxed);
  queuedPattern.store(queued_, std::memory_order_relaxed);

  // MIDI note offs
  if (midiOut)
    for (int t = 0; t < NT; t++)
      if (noteOffLeft_[t] > 0) {
        if (noteOffLeft_[t] < n) {
          midiOut->push_back({noteOffLeft_[t], (uint8_t)(0x80 | noteOffMsg_[t][0]), noteOffMsg_[t][1], 0});
          noteOffLeft_[t] = 0;
        } else noteOffLeft_[t] -= n;
      }

  // render, starting the voices at their sample
  std::stable_sort(hitsBlock_.begin(), hitsBlock_.end(), [](const Hit& a, const Hit& b) { return a.offset < b.offset; });
  for (auto* b : {&busL_, &busR_, &dlyL_, &dlyR_, &rvbL_, &rvbR_}) std::fill(b->begin(), b->begin() + n, 0.f);
  int pos = 0;
  auto renderAll = [&](int to) {
    for (int t = 0; t < NT; t++)
      for (auto& v : voice_[t]) renderVoice(v, t, m, busL_.data(), busR_.data(), pos, to);
    pos = to;
  };
  for (const Hit& h : hitsBlock_) {
    renderAll(h.offset);
    startVoice(h.t, h.hasTrig ? &h.trig : nullptr, h.vel, m, h.a, h.b);
  }
  renderAll(n);

  double dsamp = std::min(2.0, 0.75 * 60.0 / tempoV) * sr_;
  float lpCoef = (float)(1.0 - std::exp(-2 * PI * 3500.0 / sr_));
  delay_.process(dlyL_.data(), dlyR_.data(), busL_.data(), busR_.data(), n, dsamp, 0.42f, lpCoef);
  reverb_.process(rvbL_.data(), rvbR_.data(), busL_.data(), busR_.data(), n, 1.2f);

  // master volume: 80 = 0 dB, 100 = +6 dB. No limiter, no hidden headroom: the level is yours
  // (the DAW works in floating point; watch its meters)
  const float target = m.vol <= 80 ? (m.vol / 80.f) * (m.vol / 80.f) : std::pow(10.f, 6.f / 20.f * (m.vol - 80) / 20.f);
  const float step = (target - masterGain_) / n;
  for (int i = 0; i < n; i++) {
    masterGain_ += step;
    outL[i] = busL_[i] * masterGain_;
    outR[i] = busR_[i] * masterGain_;
  }

  // meters: the highest level since the hub took it
  {
    float pi = 0, po = 0;
    if (inL) for (int i = 0; i < n; i++) pi = std::max(pi, std::fabs(inL[i]));
    if (inR) for (int i = 0; i < n; i++) pi = std::max(pi, std::fabs(inR[i]));
    for (int i = 0; i < n; i++) po = std::max(po, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
    if (pi > inPeak.load(std::memory_order_relaxed)) inPeak.store(pi, std::memory_order_relaxed);
    if (po > outPeak.load(std::memory_order_relaxed)) outPeak.store(po, std::memory_order_relaxed);
  }

  // resample: the output (or the side-chain input) into the record buffer
  if (recL_) {
    const float* sl = recSrc_ == 1 ? inL : outL;
    const float* sr = recSrc_ == 1 ? (inR ? inR : inL) : outR;
    int i0 = 0;
    if (recArmed_) {   // waiting for the sound: keep the last few ms for the pre-roll
      const int P = (int)preL_.size();
      int at = -1;
      for (int i = 0; i < n; i++) {
        float a = sl ? sl[i] : 0.f, b = sl ? sr[i] : 0.f;
        if (std::fabs(a) >= recThr_ || std::fabs(b) >= recThr_) { at = i; break; }
        preL_[preW_] = a; preR_[preW_] = b;
        if (++preW_ >= P) preW_ = 0;
      }
      if (at >= 0) {
        int k = std::min(preN_, recCap_);
        for (int j = 0; j < k; j++) {
          int idx = ((preW_ - k + j) % P + P) % P;
          recL_[j] = preL_[idx];
          recR_[j] = preR_[idx];
        }
        recPos_ = k;
        recArmed_ = false;
        recArmed = false;
        i0 = at;
      } else {
        i0 = n;
      }
    }
    if (!recArmed_) {
      int k = std::min(n - i0, recCap_ - recPos_);
      if (sl) for (int i = 0; i < k; i++) { recL_[recPos_ + i] = sl[i0 + i]; recR_[recPos_ + i] = sr[i0 + i]; }
      else for (int i = 0; i < k; i++) recL_[recPos_ + i] = recR_[recPos_ + i] = 0;
      recPos_ += k;
    }
    recFrames.store(recPos_, std::memory_order_relaxed);
    if (recPos_ >= recCap_) {
      Event e{Event::REC_DONE};
      e.recL = recL_; e.recR = recR_; e.v = recPos_; e.t = (int)sr_;
      events.push(e);
      recL_ = recR_ = nullptr;
      recording = false;
    }
  }
}

}  // namespace passo
