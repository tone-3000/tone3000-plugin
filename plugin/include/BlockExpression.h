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

// Unlike the MIDI footswitch target (block1Power), a host writes an
// absolute state to blockPower1. Power also works with expression off.
class PowerParameter final : public juce::RangedAudioParameter {
public:
  PowerParameter(bool right, int index, std::atomic<bool>& dirty)
      : RangedAudioParameter(
            juce::ParameterID{(right ? "rightBlockPower" : "blockPower") + juce::String(index + 1),
                              132 + (right ? kPositions : 0) + index},
            (right ? "R Block " : "Block ") + juce::String(index + 1) + " Power"),
        powerDirty(dirty) {}

  const juce::NormalisableRange<float>& getNormalisableRange() const override { return range; }
  int getNumSteps() const override { return 2; }
  bool isDiscrete() const override { return true; }
  bool isBoolean() const override { return true; }
  float getDefaultValue() const override { return 1.0f; }
  float getValue() const override {
    const int value = pending.load();
    return (value < 0 ? mirror.load() : value != 0) ? 1.0f : 0.0f;
  }
  void setValue(float value) override {
    // A stopped host can flush a write and read it back without rendering.
    // Reject empty positions now, just as a render would discard them.
    if (!occupied.load() || !std::isfinite(value)) return;
    pending.store(value >= 0.5f ? 1 : 0);
    powerDirty.store(true);
  }
  juce::String getText(float value, int) const override { return value >= 0.5f ? "On" : "Off"; }
  float getValueForText(const juce::String& text) const override {
    return text.trim().equalsIgnoreCase("On") || text.getFloatValue() >= 0.5f ? 1.0f : 0.0f;
  }

  void reflect(const bool* target, bool structuralEdit) {
    const bool wasOccupied = occupied.exchange(target != nullptr);
    const bool enabled = target == nullptr || *target;
    // A stopped controller can cache an ignored Off while a slot is empty.
    // Refresh it on insertion even if the new block starts at the default.
    if (mirror.exchange(enabled) != enabled || (!wasOccupied && target != nullptr))
      notify.store(structuralEdit);
  }
  void publishMirror() {
    if (notify.exchange(false) && pending.load() < 0)
      sendValueChangedMessageToListeners(getValue());
  }
  void cancelNotification() { notify.store(false); }

  bool exchangeWith(bool* target, bool reset) {
    const int value = pending.load() >= 0 ? pending.exchange(-1) : -1;
    if (value >= 0) cancelNotification();
    const bool changed = !reset && target != nullptr && value >= 0 && *target != (value != 0);
    if (changed) *target = value != 0;
    occupied.store(target != nullptr);
    mirror.store(target == nullptr || *target);
    return changed;
  }

private:
  const juce::NormalisableRange<float> range{0.0f, 1.0f, 1.0f};
  std::atomic<bool>& powerDirty;
  std::atomic<bool> occupied{false};
  std::atomic<bool> mirror{true};
  std::atomic<bool> notify{false};
  std::atomic<int> pending{-1};
};

}  // namespace t3k::expression
