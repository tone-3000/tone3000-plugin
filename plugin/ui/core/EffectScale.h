// Effect settings are stored in musical units. Only percentages are stored
// as fractions. Keep the artwork, knob readout and type-in editor in sync.
#pragma once

#include <string_view>

#include "ChainEffect.h"
#include "KnobScale.h"

namespace t3k::ui {

inline double effectUnits(const EffectControl& c) {
  return std::string_view(c.unit) == "%" ? 100.0 : 1.0;
}

inline int effectDecimals(const EffectControl& c) {
  const std::string_view unit(c.unit);
  if (c.step > 0) return 0;
  if (c.member == &EffectParams::fxRate || unit == "s" || unit.empty()) return 2;
  if (unit == "dB" || unit == "oct" || (unit == "ms" && c.max <= 200)) return 1;
  return 0;
}

inline juce::String effectValueText(const EffectControl& c, float value) {
  if (c.member == &EffectParams::fxSync) {
    const auto index = juce::jlimit(0, static_cast<int>(syncLabels.size()) - 1, juce::roundToInt(value));
    return syncLabels[static_cast<size_t>(index)];
  }
  if (c.member == &EffectParams::fxHost) return value > 0.5f ? "On" : "Off";
  auto text = labels::toFixed(value * effectUnits(c), effectDecimals(c));
  if (*c.unit) text << " " << c.unit;
  return text;
}

inline KnobScale effectKnobScale(const EffectControl& c) {
  const auto units = effectUnits(c);
  const auto make = c.log ? scales::logarithmic : scales::linear;
  return make(c.min * units, c.max * units, c.unit, effectDecimals(c));
}

}  // namespace t3k::ui
