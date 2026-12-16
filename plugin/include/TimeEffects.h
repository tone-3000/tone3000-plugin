#pragma once
#include "ChainEffect.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

// One wet-only chain block. Separate channel histories share one modulation
// phase and control ramps so identical inputs stay identical. Only prepare()
// allocates. The chain owns gain, dry/wet blend, bypass and denormal handling.
class TimeEffects {
public:
  static constexpr double kCentreMs = 3.0;
  static constexpr double kSweepMs = 2.5;
  static constexpr double kMaxFlangerMs = kCentreMs + kSweepMs;

  void prepare(ChainEffect effect, double rate) {
    reset();
    // Reject invalid sizes before narrowing to int. A 16x chain runs at 768 kHz.
    if (effect == ChainEffect::none || !(rate >= 10.0 && rate <= 768000.0)) {
      kind = ChainEffect::none;
      history.setSize(0, 0);
      return;
    }
    kind = effect;
    sampleRate = rate;
    const double maxMs = kind == ChainEffect::delay ? EffectParams::kMaxTime : kMaxFlangerMs;
    // Allow room for the four flanger taps, even at very low rates.
    const int frames = static_cast<int>(std::ceil(rate * maxMs * 0.001)) + 4;
    if (history.getNumSamples() != frames) {
      history.setSize(2, frames);
      history.clear();
    }
    feedback.reset(rate, kFadeSeconds);
    lfoRate.reset(rate, kFadeSeconds);
    depth.reset(rate, kFadeSeconds);
    tapBlend.reset(rate, kFadeSeconds);
  }

  // Invalidate the history in constant time, including on an audio-thread
  // bypass. No sample predating this reset can enter the feedback loop.
  void reset() noexcept {
    head = valid = channels = 0;
    phase = 0.0;
  }

  void process(juce::AudioBuffer<float>& buffer, const EffectParams& params) noexcept {
    const int count = juce::jmin(buffer.getNumChannels(), 2);
    if (kind == ChainEffect::none || count == 0 || buffer.getNumSamples() == 0)
      return;
    if (channels != count) {
      reset();
      channels = count;
    }

    constexpr float limit = EffectParams::kMaxFeedback;
    smooth(feedback, params.fxFeedback, kind == ChainEffect::delay ? 0.0f : -limit, limit);
    if (kind == ChainEffect::delay)
      processDelay(buffer, params.fxTime);
    else
      processFlanger(buffer, params);
  }

private:
  static constexpr double kFadeSeconds = 0.025;

  void smooth(juce::LinearSmoothedValue<float>& ramp, float value, float lo, float hi) noexcept {
    const float target = juce::jlimit(lo, hi, std::isfinite(value) ? value : 0.0f);
    if (valid == 0)
      ramp.setCurrentAndTargetValue(target);
    else
      ramp.setTargetValue(target);
  }

  float read(const float* ring, int lag) const noexcept {
    if (lag > valid)
      return 0.0f;
    const int index = head - lag;
    return ring[index < 0 ? index + history.getNumSamples() : index];
  }

  template <typename ReadTap>
  void tick(float* const* audio, int frame, ReadTap readTap) noexcept {
    const float gain = feedback.getNextValue();
    for (int c = 0; c < channels; ++c) {
      auto* ring = history.getWritePointer(c);
      const float echo = readTap(ring);
      const float input = audio[c][frame] + gain * echo;
      ring[head] = std::isfinite(input) ? input : 0.0f;
      audio[c][frame] = echo;
    }
    if (++head == history.getNumSamples())
      head = 0;
    valid = juce::jmin(valid + 1, history.getNumSamples());
  }

  void processFlanger(juce::AudioBuffer<float>& buffer, const EffectParams& params) noexcept {
    smooth(lfoRate, params.fxRate, EffectParams::kMinRate, EffectParams::kMaxRate);
    smooth(depth, params.fxDepth, 0.0f, 1.0f);
    const double secondsPerSample = 1.0 / sampleRate;
    auto* const* audio = buffer.getArrayOfWritePointers();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      // Round a triangle with a cubic. Its slope is zero at both turns.
      const double t = std::abs(4.0 * phase - 2.0) - 1.0;
      const double lfo = t * (1.5 - 0.5 * t * t);
      phase += lfoRate.getNextValue() * secondsPerSample;
      if (phase >= 1.0)
        phase -= 1.0;
      const double ms = kCentreMs + kSweepMs * depth.getNextValue() * lfo;
      const double lag = juce::jmax(2.0, ms * sampleRate * 0.001);
      const int n = static_cast<int>(lag);
      const float x = static_cast<float>(lag - n);

      // Four-point Lagrange, as on Spread's moving delay. Linear interpolation
      // would dull the highs periodically at the half-sample positions.
      const float a = -x * (1 - x) * (2 - x) / 6;
      const float b = (1 + x) * (1 - x) * (2 - x) / 2;
      const float c = (1 + x) * x * (2 - x) / 2;
      const float d = -(1 + x) * x * (1 - x) / 6;
      tick(audio, i, [&](const float* ring) {
        return a * read(ring, n - 1) + b * read(ring, n) + c * read(ring, n + 1) +
               d * read(ring, n + 2);
      });
    }
  }

  void processDelay(juce::AudioBuffer<float>& buffer, float timeMs) noexcept {
    const float ms = juce::jlimit(EffectParams::kMinTime, EffectParams::kMaxTime,
                                  std::isfinite(timeMs) ? timeMs : EffectParams::kMinTime);
    const int target = juce::jmax(1, static_cast<int>(ms * sampleRate * 0.001 + 0.5));
    if (valid == 0) {
      tap = target;
      tapBlend.setCurrentAndTargetValue(1.0f);
    }

    auto* const* audio = buffer.getArrayOfWritePointers();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      // Keep each tap fixed to avoid a pitch sweep. Finish the current
      // crossfade before taking the latest request, even under automation.
      if (target != tap && !tapBlend.isSmoothing()) {
        oldTap = tap;
        tap = target;
        tapBlend.setCurrentAndTargetValue(0.0f);
        tapBlend.setTargetValue(1.0f);
      }
      const float blend = tapBlend.getNextValue();
      tick(audio, i, [&](const float* ring) {
        const float next = read(ring, tap);
        if (blend == 1.0f)
          return next;
        return (1.0f - blend) * read(ring, oldTap) + blend * next;
      });
    }
  }

  ChainEffect kind = ChainEffect::none;
  double sampleRate = 0.0;
  juce::AudioBuffer<float> history;
  int channels = 0, head = 0, valid = 0;
  juce::LinearSmoothedValue<float> feedback, lfoRate, depth, tapBlend;
  double phase = 0.0;
  int tap = 0, oldTap = 0;
};
