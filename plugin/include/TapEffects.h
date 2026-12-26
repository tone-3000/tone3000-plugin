#pragma once
#include "ChainEffect.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

// Wet-only moving and fixed taps. Only prepare() allocates. The chain
// owns gain, dry/wet blend, bypass and denormal handling.
class TapEffects {
public:
  static constexpr double kSweepMs = 2.5;
  static constexpr double kChorusSweepMs = 3.0;
  static constexpr double kMaxFlangerMs = 10.0 + kSweepMs;
  static constexpr double kMaxChorusMs = 30.0 + kChorusSweepMs;
  static constexpr double kFlutterMs = 0.8;

  void prepare(ChainEffect effect, double rate) {
    reset();
    double maxMs = 0.0;
    switch (effect) {
      case ChainEffect::delay: maxMs = EffectParams::kMaxTime; break;
      case ChainEffect::echo: maxMs = EffectParams::kMaxTime + kFlutterMs; break;
      case ChainEffect::flanger: maxMs = kMaxFlangerMs; break;
      case ChainEffect::chorus: maxMs = kMaxChorusMs; break;
      default: break;
    }
    // Reject invalid sizes before narrowing to int. A 16x chain runs at 768 kHz.
    if (maxMs == 0.0 || !(rate >= 10.0 && rate <= 768000.0)) {
      kind = ChainEffect::none;
      history.setSize(0, 0);
      return;
    }
    kind = effect;
    sampleRate = rate;
    // Allow room for the four interpolation points, even at very low rates.
    const int frames = static_cast<int>(std::ceil(rate * maxMs * 0.001)) + 4;
    if (history.getNumSamples() != frames) {
      history.setSize(2, frames);
      history.clear();
    }
    for (auto* ramp : {&feedback, &lfoRate, &depth, &stereo, &tapBlend, &pingPong,
                       &duck, &drive, &flutter, &lowCut.coeff, &lowCut.mix, &highCut.coeff,
                       &highCut.mix})
      ramp->reset(rate, kFadeSeconds);
    // Moving a 22 ms chorus tap over the ordinary 25 ms knob ramp
    // would nearly stop playback of the wet voice.
    centre.reset(rate, 0.25);
    attack = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.004)));
    release = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.180)));
  }

  // Invalidate the history in constant time, including on an audio-thread
  // bypass. No sample predating this reset can enter the feedback loop.
  void reset() noexcept {
    head = valid = channels = 0;
    phase = 0.0;
    secondPhase = 0.25;
    envelope[0] = envelope[1] = 0.0f;
    midPower = sidePower = 0.0;
    lowCut.reset();
    highCut.reset();
  }

  void process(juce::AudioBuffer<float>& buffer, const EffectParams& params,
               bool dualMono = false) noexcept {
    const int count = juce::jmin(buffer.getNumChannels(), 2);
    if (kind == ChainEffect::none || count == 0 || buffer.getNumSamples() == 0)
      return;
    const bool stereoPair = count == 2 && !dualMono;
    if (channels != count || linked != stereoPair) {
      reset();
      channels = count;
      linked = stereoPair;
    }

    const bool repeats = kind == ChainEffect::delay || kind == ChainEffect::echo;
    constexpr float limit = EffectParams::kMaxFeedback;
    smooth(feedback, params.fxFeedback, repeats ? 0.0f : -limit, limit);
    const float hp = clamp(params.fxLowCut, 0.0f, 2000.0f);
    const float lp = clamp(params.fxHighCut, 500.0f, 20000.0f);
    setCutoff(lowCut, hp, hp > 0.0f);
    setCutoff(highCut, lp, lp < 20000.0f);
    if (repeats)
      processDelay(buffer, params);
    else
      processModulation(buffer, params);
  }

private:
  static constexpr double kFadeSeconds = 0.025;
  // At 768 kHz a fade spans 19200 frames. Float accumulation can miss the
  // centre-time target by several samples and jump on the last frame.
  using Ramp = juce::LinearSmoothedValue<double>;

  static float nextFloat(Ramp& ramp) noexcept {
    return static_cast<float>(ramp.getNextValue());
  }

  static float clamp(float value, float lo, float hi) noexcept {
    return juce::jlimit(lo, hi, std::isfinite(value) ? value : 0.0f);
  }

  void smooth(Ramp& ramp, float value, float lo = 0.0f, float hi = 1.0f) noexcept {
    const float target = clamp(value, lo, hi);
    if (valid == 0)
      ramp.setCurrentAndTargetValue(target);
    else
      ramp.setTargetValue(target);
  }

  // First-order trapezoidal filters sit inside the feedback loop. Blend the
  // endpoints to identity so bypass is exact, even after a cutoff sweep.
  struct Cut {
    Ramp coeff, mix;
    double state[2]{};

    void reset() noexcept { state[0] = state[1] = 0.0; }

    void process(float* wet, int count, bool highPass) noexcept {
      if (mix.getCurrentValue() == 0.0 && !mix.isSmoothing())
        return;
      const double g = coeff.getNextValue();
      const double amount = mix.getNextValue();
      if (amount == 0.0) {
        reset();
        return;
      }
      for (int c = 0; c < count; ++c) {
        const double delta = (wet[c] - state[c]) * g;
        const double low = state[c] + delta;
        state[c] = low + delta;
        const double filtered = highPass ? wet[c] - low : low;
        wet[c] = static_cast<float>(wet[c] + amount * (filtered - wet[c]));
      }
    }
  };

  void setCutoff(Cut& cut, float hz, bool enabled) noexcept {
    if (enabled) {
      const double angle = juce::MathConstants<double>::pi * juce::jmin(hz / sampleRate, 0.49);
      const double t = std::tan(angle);
      const auto target = static_cast<float>(t / (1.0 + t));
      if (cut.mix.getCurrentValue() == 0.0)
        cut.coeff.setCurrentAndTargetValue(target);
      else
        smooth(cut.coeff, target);
    }
    smooth(cut.mix, enabled ? 1.0f : 0.0f);
  }

  float read(const float* ring, int lag) const noexcept {
    if (lag > valid)
      return 0.0f;
    const int index = head - lag;
    return ring[index < 0 ? index + history.getNumSamples() : index];
  }

  // Four-point Lagrange, as on Spread's moving delay. Linear interpolation
  // would dull the highs periodically at the half-sample positions.
  float movingTap(const float* ring, double lag) const noexcept {
    lag = juce::jmax(2.0, lag);
    const int n = static_cast<int>(lag);
    const float x = static_cast<float>(lag - n);
    const float a = -x * (1 - x) * (2 - x) / 6;
    const float b = (1 + x) * (1 - x) * (2 - x) / 2;
    const float c = (1 + x) * x * (2 - x) / 2;
    const float d = -(1 + x) * x * (1 - x) / 6;
    return a * read(ring, n - 1) + b * read(ring, n) + c * read(ring, n + 1) +
           d * read(ring, n + 2);
  }

  // Cross-feedback alone cannot move a mono guitar copied to both inputs.
  // Estimate the stereo width over several milliseconds so isolated equal
  // samples in a stereo track don't cause a pan jump. With the side signal
  // 18 dB below the mid or louder, keep the original first-repeat image.
  float bounceOffset(float left, float right, float cross) noexcept {
    if (!std::isfinite(left) || !std::isfinite(right))
      return 0.0f;
    const double mid = 0.5 * (static_cast<double>(left) + right);
    const double side = 0.5 * (static_cast<double>(left) - right);
    midPower += attack * (mid * mid - midPower);
    sidePower += attack * (side * side - sidePower);
    if (midPower <= 64.0 * sidePower)
      return 0.0f;
    return static_cast<float>(cross * mid * (1.0 - 64.0 * sidePower / midPower));
  }

  template <typename ReadTap>
  void tick(float* const* audio, int frame, ReadTap readTap, float cross = 0.0f,
            float ducking = 0.0f, float saturation = 0.0f) noexcept {
    // Both taps must be read before either channel feeds the other.
    float wet[2]{};
    float peak[2]{};
    for (int c = 0; c < channels; ++c) {
      float sample = readTap(history.getReadPointer(c), c);
      if (saturation > 0.0f) {
        // Soft tape knee with unity small-signal gain. Turning up the drive
        // cannot push a quiet feedback loop into self-oscillation.
        const float driven = 2.5f * saturation * sample;
        sample /= std::sqrt(1.0f + driven * driven);
      }
      wet[c] = std::isfinite(sample) ? sample : 0.0f;
      if (ducking > 0.0f && std::isfinite(audio[c][frame]))
        peak[c] = std::abs(audio[c][frame]);
    }
    lowCut.process(wet, channels, true);
    highCut.process(wet, channels, false);

    // Duck only the return. Stereo uses one detector for the pair, while
    // Dual Mono must let each player leave space independently.
    if (linked)
      peak[0] = juce::jmax(peak[0], peak[1]);
    float outputGain = 1.0f;
    // Steer only the fresh input. Equal and opposite offsets preserve its
    // mono sum while previous repeats continue crossing between channels.
    const float offset = linked && cross > 0.0f
                             ? bounceOffset(audio[0][frame], audio[1][frame], cross)
                             : 0.0f;
    const float gain = nextFloat(feedback);
    for (int c = 0; c < channels; ++c) {
      if (ducking > 0.0f) {
        if (c == 0 || !linked) {
          auto& level = envelope[c];
          level += (peak[c] > level ? attack : release) * (peak[c] - level);
          outputGain = 1.0f / (1.0f + 8.0f * ducking * level);
        }
      } else {
        envelope[c] = 0.0f;
      }
      const float echo = linked ? (1.0f - cross) * wet[c] + cross * wet[1 - c] : wet[c];
      const float input = audio[c][frame] + (c == 0 ? offset : -offset) + gain * echo;
      history.getWritePointer(c)[head] = std::isfinite(input) ? input : 0.0f;
      audio[c][frame] = wet[c] * outputGain;
    }
    if (++head == history.getNumSamples())
      head = 0;
    valid = juce::jmin(valid + 1, history.getNumSamples());
  }

  // Round a triangle with a cubic. Its slope is zero at both turns.
  static double wave(double position) noexcept {
    if (position >= 1.0)
      position -= 1.0;
    const double t = std::abs(4.0 * position - 2.0) - 1.0;
    return t * (1.5 - 0.5 * t * t);
  }

  static void advance(double& position, double step) noexcept {
    position += step;
    if (position >= 1.0)
      position -= 1.0;
  }

  void processModulation(juce::AudioBuffer<float>& buffer, const EffectParams& params) noexcept {
    const bool chorus = kind == ChainEffect::chorus;
    smooth(lfoRate, params.fxRate, EffectParams::kMinRate, EffectParams::kMaxRate);
    smooth(depth, params.fxDepth);
    smooth(centre, params.fxCentre, chorus ? 8.0f : 0.5f, chorus ? 30.0f : 10.0f);
    smooth(stereo, linked ? params.fxStereo : 0.0f, 0.0f, 180.0f);
    const double secondsPerSample = 1.0 / sampleRate;
    auto* const* audio = buffer.getArrayOfWritePointers();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      const double mid = centre.getNextValue();
      // Shorter centres narrow the sweep to keep the flanger above zero.
      const double span = chorus ? kChorusSweepMs : juce::jmin(kSweepMs, mid * 5.0 / 6.0);
      const double amount = span * depth.getNextValue();
      const double offset = stereo.getNextValue() / 360.0;
      tick(audio, i, [&](const float* ring, int c) {
        const double ms = mid + amount * wave(phase + c * offset);
        const float first = movingTap(ring, ms * sampleRate * 0.001);
        if (!chorus)
          return first;
        // Two independently moving voices per side, with unity total gain.
        const double other = mid + 0.8 * amount * wave(secondPhase + c * offset);
        return 0.5f * (first + movingTap(ring, other * sampleRate * 0.001));
      });
      const double step = lfoRate.getNextValue() * secondsPerSample;
      advance(phase, step);
      advance(secondPhase, 0.73 * step);
    }
  }

  void processDelay(juce::AudioBuffer<float>& buffer, const EffectParams& params) noexcept {
    const bool tape = kind == ChainEffect::echo;
    smooth(pingPong, linked ? params.fxPingPong : 0.0f);
    if (pingPong.getCurrentValue() == 0.0)
      midPower = sidePower = 0.0;
    smooth(duck, params.fxDuck);
    smooth(drive, tape ? params.fxDrive : 0.0f);
    smooth(flutter, tape ? params.fxFlutter : 0.0f);
    const float ms = clamp(params.fxTime, EffectParams::kMinTime, EffectParams::kMaxTime);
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
      const float blend = nextFloat(tapBlend);
      // Slow wow and faster flutter share a transport across channels and
      // both sides of the time crossfade. A stopped modulation is sample exact.
      double drift = 0.0;
      if (tape) {
        drift = kFlutterMs * sampleRate * 0.001 * flutter.getNextValue() *
                (0.8 * wave(phase) + 0.2 * wave(secondPhase));
        advance(phase, 0.53 / sampleRate);
        advance(secondPhase, 5.11 / sampleRate);
      }
      tick(audio, i, [&](const float* ring, int) {
        const auto at = [&](int lag) {
          return drift == 0.0 || lag < 2 ? read(ring, lag) : movingTap(ring, lag + drift);
        };
        const float next = at(tap);
        if (blend == 1.0f)
          return next;
        return (1.0f - blend) * at(oldTap) + blend * next;
      }, nextFloat(pingPong), nextFloat(duck), nextFloat(drive));
    }
  }

  ChainEffect kind = ChainEffect::none;
  double sampleRate = 0.0;
  juce::AudioBuffer<float> history;
  int channels = 0, head = 0, valid = 0;
  bool linked = false;
  Ramp feedback, lfoRate, depth, centre, stereo, tapBlend, pingPong, duck, drive, flutter;
  Cut lowCut, highCut;
  float envelope[2]{}, attack = 0.0f, release = 0.0f;
  double midPower = 0.0, sidePower = 0.0;
  double phase = 0.0, secondPhase = 0.25;
  int tap = 0, oldTap = 0;
};
