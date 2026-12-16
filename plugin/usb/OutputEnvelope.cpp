#include "OutputEnvelope.h"

#include <algorithm>

namespace t3k::usb {

void OutputEnvelope::start(int holdFrames, int rampFrames) {
  hold_ = std::max(holdFrames, 0);
  ramp_ = std::max(rampFrames, 1);
  position_ = 0;
  fadeOutRequested_.store(false, std::memory_order_relaxed);
  silent_.store(false, std::memory_order_release);
}

void OutputEnvelope::apply(float* frames, int count, int channels) {
  const bool out = fadeOutRequested_.load(std::memory_order_acquire);
  if (!out && hold_ == 0 && position_ == ramp_) return;
  const float scale = 1.0f / static_cast<float>(ramp_);
  for (int f = 0; f < count; ++f) {
    if (out)
      position_ = std::max(position_ - 1, 0);
    else if (hold_ > 0)
      --hold_;
    else
      position_ = std::min(position_ + 1, ramp_);
    const float gain = static_cast<float>(position_) * scale;
    float* frame = frames + static_cast<long>(f) * channels;
    for (int ch = 0; ch < channels; ++ch) frame[ch] *= gain;
  }
  if (out && position_ == 0) silent_.store(true, std::memory_order_release);
}

}  // namespace t3k::usb
