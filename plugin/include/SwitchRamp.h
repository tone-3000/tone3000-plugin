#pragma once

#include "ChainBlock.h"

namespace t3k {

// Return true only after a requested mute has landed. A fixed callback
// size should end the switch ramp on its last sample. Otherwise a 288-frame
// ramp at 48 kHz leaves 224 silent frames at a buffer size of 256.
inline bool applySwitchRamp(juce::AudioBuffer<float>& buffer, juce::LinearSmoothedValue<float>& gain,
                            double rate, float seconds, bool pending) {
  const int count = buffer.getNumSamples();
  const float target = pending ? 0.0f : 1.0f;
  int start = 0;
  if (target != gain.getTargetValue()) {
    const float current = gain.getCurrentValue();
    if (pending && seconds == static_cast<float>(kSwitchFadeSeconds) && count > 0) {
      const int frames = juce::jmax(1, juce::roundToInt(rate * seconds));
      start = juce::jmax(0, count - frames);
      gain.reset(frames < count ? frames : frames / count * count);
    } else {
      gain.reset(rate, seconds);
    }
    gain.setCurrentAndTargetValue(current);
    gain.setTargetValue(target);
  }

  if (gain.isSmoothing()) {
    for (int i = 0; i < count; ++i) {
      // A quick second switch can interrupt the up-ramp below unity.
      const float g = i < start ? gain.getCurrentValue() : gain.getNextValue();
      for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.getWritePointer(ch)[i] *= g;
    }
  } else if (pending) {
    buffer.clear();
  }
  return pending && !gain.isSmoothing();
}

}  // namespace t3k
