#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include <cmath>

#include "BlockExpressionIds.h"

namespace t3k::expression {

// A fixed host address, not a second copy of the chain in the APVTS tree.
// The block owns the saved value (including the half-wet default of long IRs).
// A write is a one-shot command, even when it equals the last host value.
// Otherwise an idle automation slot could overwrite a preset or undo forever.
class Parameter final : public juce::RangedAudioParameter {
public:
  Parameter(bool right, int index, Control control, const std::atomic<bool>& active)
      : RangedAudioParameter(juce::ParameterID{expression::id(right, index, control),
                                                60 + ((right ? kPositions : 0) + index) * count + control},
                             expression::name(right, index, control)),
        enabled(active), isMix(control == mix), mirror(getDefaultValue()) {}

  const juce::NormalisableRange<float>& getNormalisableRange() const override { return range; }
  float getDefaultValue() const override { return isMix ? 1.0f : 0.5f; }
  float getValue() const override {
    const auto value = pending.load();
    return value >= 0.0f ? value : mirror.load();
  }
  void setValue(float value) override {
    if (enabled.load() && std::isfinite(value))
      pending.store(juce::jlimit(0.0f, 1.0f, value));
  }
  juce::String getText(float value, int maxLength) const override {
    const auto tenths = juce::roundToInt(isMix ? value * 1000.0f : (value - 0.5f) * 480.0f);
    const auto text = juce::String(static_cast<float>(tenths) / 10.0f, 1) + (isMix ? "%" : " dB");
    return maxLength > 0 ? text.substring(0, maxLength) : text;
  }
  float getValueForText(const juce::String& text) const override {
    const float value = text.getFloatValue();
    return juce::jlimit(0.0f, 1.0f, isMix ? value / 100.0f : value / 48.0f + 0.5f);
  }

  // Called under the chain lock. No host notifications, allocation or
  // additional lock in the render path. Empty slots drain writes too.
  bool exchangeWith(float* target, bool reset, bool* defaultPending = nullptr) {
    const auto value = pending.load() >= 0.0f ? pending.exchange(-1.0f) : -1.0f;
    const bool wrote = !reset && target != nullptr && value >= 0.0f;
    const bool changed = wrote && !juce::exactlyEqual(*target, value);
    // Explicitly choosing the initial Mix is still a choice. The IR loader
    // must not replace it when the first successful download completes.
    if (wrote && defaultPending != nullptr) *defaultPending = false;
    if (changed) *target = value;
    const float current = target != nullptr ? *target : getDefaultValue();
    if (!juce::exactlyEqual(mirror.load(), current)) mirror.store(current);
    return changed;
  }

  void discard() { pending.store(-1.0f); }

private:
  const std::atomic<bool>& enabled;
  const bool isMix;
  const juce::NormalisableRange<float> range{0.0f, 1.0f};
  std::atomic<float> mirror, pending{-1.0f};
};

using Slot = std::array<Parameter*, count>;

}  // namespace t3k::expression
