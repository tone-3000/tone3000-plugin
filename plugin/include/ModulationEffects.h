#pragma once
#include "ChainEffect.h"
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <cmath>
#include <numbers>

// One wet path per block. Clocks and knob ramps are shared across channels,
// while the filters, detector and delay lines follow each input independently.
class ModulationEffects {
public:
  void prepare(ChainEffect effect, double sampleRate) {
    kind = ChainEffect::none;
    if (!(sampleRate >= 8000.0 && sampleRate <= 768000.0))
      return;
    rate = sampleRate;
    period = 1.0 / rate;
    kind = effect;
    if (kind == ChainEffect::rotary) {
      // Separate drum and horn paths per side, plus cubic interpolation margin.
      rotor.setMaximumDelayInSamples(static_cast<int>(std::ceil(0.0015 * rate)) + 4);
      rotor.prepare({rate, 1, 4});
    }
    reset();
  }

  void reset() noexcept {
    channels = 0;
    phase = drumPhase = 0.0;
    states = {};
    if (kind == ChainEffect::rotary)
      rotor.reset();
  }

  void process(juce::AudioBuffer<float>& buffer, const EffectParams& p) noexcept {
    const int count = juce::jmin(buffer.getNumChannels(), 2);
    const int frames = buffer.getNumSamples();
    if (count == 0 || frames == 0 || kind == ChainEffect::none)
      return;
    if (channels != count)
      reset();
    setTargets(p);
    channels = count;
    auto* const* audio = buffer.getArrayOfWritePointers();
    switch (kind) {
      case ChainEffect::phaser: processPhaser(audio, frames); break;
      case ChainEffect::tremolo: processTremolo(audio, frames); break;
      case ChainEffect::rotary: processRotary(audio, frames); break;
      case ChainEffect::envelope: processEnvelope(audio, frames); break;
      default: break;
    }
  }

  bool needsStereoFeed(bool spreadPre) const noexcept {
    return kind != ChainEffect::tremolo ||
           (depth.getCurrentValue() > 0 && (spreadPre || stereo.getCurrentValue() > 0));
  }

private:
  using Ramp = juce::LinearSmoothedValue<double>;
  using FastMath = juce::dsp::FastMathApproximations;

  static double clamp(double value, double lo, double hi) noexcept {
    return juce::jlimit(lo, hi, std::isfinite(value) ? value : 0.0);
  }

  // Leave headroom for resonant peaks, but keep bad input out of all histories.
  static float bounded(double x) noexcept { return static_cast<float>(clamp(x, -8.0, 8.0)); }

  void glide(Ramp& ramp, double target, double seconds = 0.025) noexcept {
    if (channels == 0) {
      ramp.setCurrentAndTargetValue(target);
    } else if (target != ramp.getTargetValue()) {
      const auto from = ramp.getCurrentValue();
      ramp.reset(rate, seconds);
      ramp.setCurrentAndTargetValue(from);
      ramp.setTargetValue(target);
    }
  }

  void setTargets(const EffectParams& p) noexcept {
    if (kind == ChainEffect::envelope) {
      glide(cutoff, clamp(p.fxCutoff, 60.0, 4000.0));
      glide(damping, 1.0 / clamp(p.fxResonance, 0.5, 8.0));
      const auto db = clamp(p.fxSensitivity, -24.0, 24.0);
      glide(sensitivity, FastMath::exp(db * (std::numbers::ln10 / 20.0)));
      glide(range, clamp(p.fxRange, -4.0, 4.0));
      // Bilinear one-pole coefficients. No exp() even on single-sample blocks.
      const auto coefficient = [this](double ms) { return 1.0 / (0.5 + 0.001 * rate * ms); };
      glide(attack, coefficient(clamp(p.fxAttack, 0.5, 100.0)));
      glide(release, coefficient(clamp(p.fxRelease, 10.0, 1200.0)));
      return;
    }

    glide(depth, clamp(p.fxDepth, 0.0, 1.0));
    glide(stereo, clamp(p.fxStereo, 0.0, 180.0) / 360.0);
    if (kind == ChainEffect::rotary) {
      const double hz = clamp(p.fxRate, 0.1, 9.0);
      const double seconds = clamp(p.fxRamp, 0.1, 5.0);
      glide(speed, hz, seconds);
      glide(drumSpeed, 0.78 * hz, 1.5 * seconds);
      glide(cutoff, clamp(p.fxCrossover, 300.0, 1500.0));
      glide(balance, clamp(p.fxBalance, 0.0, 1.0));
    } else if (kind == ChainEffect::phaser) {
      glide(speed, clamp(p.fxRate, 0.05, 10.0));
      glide(cutoff, clamp(p.fxCentre, 150.0, 4000.0));
      glide(feedback, clamp(p.fxFeedback, -0.9, 0.9));
      glide(stagePair, std::round(clamp(p.fxStages, 2.0, 8.0) * 0.5) - 1.0);
    } else if (kind == ChainEffect::tremolo) {
      glide(speed, clamp(p.fxRate, 0.05, 15.0));
      glide(shape, clamp(p.fxShape, 0.0, 1.0));
    }
  }

  // Fold cosine into a quarter-wave so the rational sine approximation
  // joins continuously at both ends, including negative microphone offsets.
  static double wave(double cycle) noexcept {
    if (cycle >= 1.0)
      cycle -= 1.0;
    if (cycle < 0.0)
      cycle += 1.0;
    const double triangle = std::abs(4.0 * cycle - 2.0) - 1.0;
    return FastMath::sin(juce::MathConstants<double>::halfPi * triangle);
  }

  void advance(double& cycle, Ramp& hz) const noexcept {
    cycle += hz.getNextValue() * period;
    if (cycle >= 1.0)
      cycle -= 1.0;
  }

  double warp(double hz) const noexcept {
    return FastMath::tan(juce::MathConstants<double>::pi * juce::jmin(hz * period, 0.45));
  }

  static double octaveRatio(double octaves) noexcept {
    return FastMath::exp(std::numbers::ln2 * octaves);
  }

  void processPhaser(float* const* audio, int frames) noexcept {
    for (int i = 0; i < frames; ++i) {
      const double offset = stereo.getNextValue();
      const double octaves = 2.0 * depth.getNextValue();
      const double centre = cutoff.getNextValue();
      const double fb = feedback.getNextValue();
      const double tap = stagePair.getNextValue();
      for (int c = 0; c < channels; ++c) {
        auto& state = states[static_cast<size_t>(c)];
        const double g = warp(centre * octaveRatio(octaves * wave(phase + c * offset)));
        // Normalised allpass lattice. Each rotation preserves signal plus
        // stored energy even when the frequency moves under feedback.
        const double a = (g - 1.0) / (g + 1.0);
        const double b = std::sqrt(1.0 - a * a);
        double x = bounded(audio[c][i]) * (1.0 - 0.5 * std::abs(fb)) + fb * state.last;
        double wet = 0.0;
        for (int pair = 0; pair < 4; ++pair) {
          for (double& z : state.pairs[static_cast<size_t>(pair)]) {
            const double y = a * x + b * z;
            z = b * x - a * z;
            x = y;
          }
          // Keep every stage warm and interpolate neighbouring pair outputs.
          wet += x * juce::jmax(0.0, 1.0 - std::abs(tap - pair));
        }
        state.last = audio[c][i] = bounded(wet);
      }
      advance(phase, speed);
    }
  }

  void processTremolo(float* const* audio, int frames) noexcept {
    for (int i = 0; i < frames; ++i) {
      const double offset = stereo.getNextValue();
      const double amount = depth.getNextValue();
      const double hardness = shape.getNextValue();
      for (int c = 0; c < channels; ++c) {
        const double sine = wave(phase + c * offset);
        // The square end still has short, rounded transitions at zero.
        const double edge = juce::jlimit(-1.0, 1.0, 16.0 * sine);
        const double square = edge * (1.5 - 0.5 * edge * edge);
        const double lfo = sine + hardness * (square - sine);
        audio[c][i] = bounded(audio[c][i] * (1.0 - 0.5 * amount * (1.0 - lfo)));
      }
      advance(phase, speed);
    }
  }

  // Trapezoidal state-variable lowpass for both the swept resonant filter
  // and the two Butterworth sections of the rotary's LR4 crossover.
  struct Filter {
    double band = 0.0, low = 0.0;

    double process(double x, double g, double k, double* allpass = nullptr) noexcept {
      const double hi = (x - (k + g) * band - low) / (1.0 + g * (k + g));
      const double bp = band + g * hi;
      band = bp + g * hi;
      const double lp = low + g * bp;
      low = lp + g * bp;
      if (allpass != nullptr)
        *allpass = x - 2.0 * k * bp;
      return lp;
    }
  };

  void processEnvelope(float* const* audio, int frames) noexcept {
    for (int i = 0; i < frames; ++i) {
      const double base = cutoff.getNextValue();
      const double k = damping.getNextValue();
      const double gain = sensitivity.getNextValue();
      const double octaves = range.getNextValue();
      const double rise = attack.getNextValue();
      const double fall = release.getNextValue();
      for (int c = 0; c < channels; ++c) {
        auto& state = states[static_cast<size_t>(c)];
        const double x = bounded(audio[c][i]);
        const double delta = juce::jmin(1.0, gain * std::abs(x)) - state.envelope;
        state.envelope += delta * (delta > 0.0 ? rise : fall);
        const double hz = base * octaveRatio(octaves * state.envelope);
        audio[c][i] = bounded(state.first.process(x, warp(hz), k));
      }
    }
  }

  void processRotary(float* const* audio, int frames) noexcept {
    constexpr double k = juce::MathConstants<double>::sqrt2;
    const double ms = rate * 0.001;
    for (int i = 0; i < frames; ++i) {
      const double offset = stereo.getNextValue();
      const double amount = depth.getNextValue();
      const double g = warp(cutoff.getNextValue());
      const double mix = balance.getNextValue();
      const double bass = juce::jmin(1.0, 2.0 * (1.0 - mix));
      const double treble = juce::jmin(1.0, 2.0 * mix);
      for (int c = 0; c < channels; ++c) {
        auto& state = states[static_cast<size_t>(c)];
        double sum;
        const double lp = state.first.process(bounded(audio[c][i]), g, k, &sum);
        const double low = state.second.process(lp, g, k);
        rotor.pushSample(2 * c, static_cast<float>(low));
        rotor.pushSample(2 * c + 1, static_cast<float>(sum - low));

        // Counter-rotating radiators. The near side is louder and arrives
        // earlier. The changing path length gives each band its own Doppler.
        const double drum = amount * wave(drumPhase - c * offset);
        const double horn = amount * wave(phase + c * offset);
        const auto drumLag = static_cast<float>(ms * (1.0 - 0.24 * drum));
        const auto hornLag = static_cast<float>(ms * (1.0 - 0.45 * horn));
        const double lows = rotor.popSample(2 * c, drumLag) * (1.0 + 0.22 * drum);
        const double highs = rotor.popSample(2 * c + 1, hornLag) * (1.0 + 0.45 * horn);
        audio[c][i] = bounded(bass * lows + treble * highs);
      }
      advance(phase, speed);
      advance(drumPhase, drumSpeed);
    }
  }

  struct Channel {
    std::array<std::array<double, 2>, 4> pairs{};
    double last = 0.0, envelope = 0.0;
    Filter first, second;
  };

  ChainEffect kind = ChainEffect::none;
  double rate = 48000.0, period = 1.0 / 48000.0;
  double phase = 0.0, drumPhase = 0.0;
  int channels = 0;
  std::array<Channel, 2> states{};
  Ramp speed, depth, stereo, cutoff, feedback, stagePair, shape, drumSpeed, balance;
  Ramp damping, sensitivity, range, attack, release;
  juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Lagrange3rd> rotor;
};
