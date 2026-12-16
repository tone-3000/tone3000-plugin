#pragma once
#include <juce_core/juce_core.h>
#include <cmath>

enum class ChainEffect { none, delay, flanger };

// Stored in musical units. The block already owns its wet/dry mix and power.
struct EffectParams {
  static constexpr float kMinTime = 10.0f;
  static constexpr float kMaxTime = 2000.0f;
  static constexpr float kMinRate = 0.05f;
  static constexpr float kMaxRate = 5.0f;
  static constexpr float kMaxFeedback = 0.9f;

  float fxTime = 375.0f;  // ms
  float fxRate = 0.25f;   // Hz
  float fxDepth = 0.50f;
  float fxFeedback = 0.35f;
};

inline ChainEffect effectFromString(const juce::String& name) {
  if (name == "delay")
    return ChainEffect::delay;
  if (name == "flanger")
    return ChainEffect::flanger;
  return ChainEffect::none;
}

inline juce::String effectToString(ChainEffect kind) {
  switch (kind) {
    case ChainEffect::delay: return "delay";
    case ChainEffect::flanger: return "flanger";
    case ChainEffect::none: break;
  }
  return {};
}

inline EffectParams defaultEffectParams(ChainEffect kind) {
  EffectParams params;
  if (kind == ChainEffect::flanger)
    params.fxFeedback = 0.25f;
  return params;
}

inline float defaultEffectMix(ChainEffect kind) {
  switch (kind) {
    case ChainEffect::delay: return 0.25f;
    case ChainEffect::flanger: return 0.35f;
    case ChainEffect::none: break;
  }
  return 1.0f;
}

// Editor edits and snapshot restores share the same validation. Clamp before
// narrowing to float so even a very large finite value lands on the end stop.
inline bool setEffectParam(EffectParams& params, ChainEffect kind, const juce::String& key,
                           double value) {
  if (!std::isfinite(value))
    return false;
  const auto clamp = [value](double lo, double hi) {
    return static_cast<float>(juce::jlimit(lo, hi, value));
  };
  if (kind == ChainEffect::delay && key == "fxTime")
    params.fxTime = clamp(EffectParams::kMinTime, EffectParams::kMaxTime);
  else if (kind == ChainEffect::flanger && key == "fxRate")
    params.fxRate = clamp(EffectParams::kMinRate, EffectParams::kMaxRate);
  else if (kind == ChainEffect::flanger && key == "fxDepth")
    params.fxDepth = clamp(0.0, 1.0);
  else if (key == "fxFeedback" && (kind == ChainEffect::delay || kind == ChainEffect::flanger))
    params.fxFeedback = clamp(kind == ChainEffect::delay ? 0.0f : -EffectParams::kMaxFeedback,
                              EffectParams::kMaxFeedback);
  else
    return false;
  return true;
}
