#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>

namespace t3k {

// Both trims cover -24 to +24 dB linearly. Keep the starting pair for one
// gesture so crossing an Out limit and dragging back restores the original trim.
class LinkedGainGesture {
public:
  void reset() { id_.clear(); }

  float outputFor(double input, double output, float nextInput, const juce::String& id) {
    if (id.isEmpty() || id != id_) {
      id_ = id;
      startInput_ = input;
      startOutput_ = output;
    }
    return static_cast<float>(std::clamp(startOutput_ - (nextInput - startInput_), 0.0, 1.0));
  }

private:
  juce::String id_;
  double startInput_ = 0, startOutput_ = 0;
};

}  // namespace t3k
