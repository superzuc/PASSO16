// Sampler tools (MPC style): transient detection for the chop, and destructive edits on a copy
// of a sound. Pure functions on Samples, no threads: the hub calls them with its lock held.
#pragma once
#include <string>
#include <vector>

#include "sample.h"

namespace passo {

// slice points (frames, the first is always 0) where a new hit starts.
// sens 0..100: higher = more slices. minGapSec: two slices are at least this far apart.
std::vector<int> detectTransients(const Sample& s, int sens, double minGapSec = 0.06, int maxPoints = 64);

// a copy of frames a..b (b excluded), as a sound of its own (not built-in)
Sample* copyRegion(const Sample& s, int a, int b);

// edits on [a, b) of s (whole sound when a >= b). op: trim, normalize, fadein, fadeout, reverse,
// silence, gain (db). Returns an error message, empty when done.
std::string editSample(Sample& s, const std::string& op, int a, int b, double db = 0);

}  // namespace passo
