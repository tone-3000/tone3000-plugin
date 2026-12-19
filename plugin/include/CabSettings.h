#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <array>
#include <cmath>

namespace t3k {

// All controls use the same normalised ranges as the card's knobs. A
// missing mixer in an older project always means a single, untouched IR.
struct CabSettings {
  enum Control { level, pan, delay, lowCut, highCut, invert, count };
  using Strip = std::array<float, count>;
  static constexpr Strip defaults{0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f};
  static constexpr const char* keys[2][count] = {
      {"cabALevel", "cabAPan", "cabADelay", "cabALow", "cabAHigh", "cabAInvert"},
      {"cabBLevel", "cabBPan", "cabBDelay", "cabBLow", "cabBHigh", "cabBInvert"}};
  static constexpr const char* blendKey = "cabBlend";
  static constexpr float maxDelayMs = 10.0f;
  static double lowHz(double n) { return 20.0 * std::pow(50.0, n); }
  static double highHz(double n) { return 1000.0 * std::pow(20.0, n); }

  float blend = 0.5f;
  Strip strips[2]{defaults, defaults};

  template <typename Fn>
  void visit(Fn fn) {
    fn(blendKey, blend);
    for (int i = 0; i < 2; ++i)
      for (int j = 0; j < count; ++j)
        fn(keys[i][j], strips[i][j]);
  }

  bool set(const juce::String& key, double value) {
    if (!std::isfinite(value)) return false;
    bool found = false;
    visit([&](const char* name, float& control) {
      if (key == name) {
        control = static_cast<float>(juce::jlimit(0.0, 1.0, value));
        found = true;
      }
    });
    return found;
  }

  template <typename State>
  static CabSettings read(const State& state) {
    CabSettings result;
    result.visit([&](const char* key, float& control) {
      const float v = state.getProperty(key, control);
      if (std::isfinite(v)) control = juce::jlimit(0.0f, 1.0f, v);
    });
    return result;
  }
};

}  // namespace t3k
