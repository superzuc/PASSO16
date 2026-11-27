// Audio samples: the 16 built-in sounds (generated, no files) and WAV files.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace passo {

struct Sample {
  std::vector<float> L, R;   // R empty = mono
  double sr = 48000;
  bool builtin = false;      // built-in sounds live for the whole process, never freed
  int frames() const { return (int)L.size(); }
  bool stereo() const { return !R.empty(); }
};

// the built-in sound of track t (0..15), generated the first time
const Sample* builtinSample(int t);

// WAV: PCM 8/16/24/32 bit or float 32/64, any channels (the first two are kept)
Sample* parseWav(const uint8_t* data, size_t size, std::string* err = nullptr);
std::vector<uint8_t> writeWavFloat(const Sample& s);

// drops the silence at the start (recordings), keeps a few samples before the first sound
void trimLeadingSilence(Sample& s, float thr = 0.01f);

}  // namespace passo
