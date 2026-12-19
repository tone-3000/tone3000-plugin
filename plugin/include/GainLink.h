#pragma once

#include <algorithm>

namespace t3k {

// Both trims cover -24 to +24 dB linearly. Apply the actual movement of In
// to the current Out, so a manual trim or a hard stop sets the new offset.
inline float linkedOutputGain(float input, float output, float nextInput) {
  return std::clamp(output - (nextInput - input), 0.0f, 1.0f);
}

}  // namespace t3k
