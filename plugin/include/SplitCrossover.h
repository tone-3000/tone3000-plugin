#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>

/**
 * The frequency split of a branched stereo rig: a two-band Linkwitz-Riley
 * crossover between the shared head and the two chains. The low band feeds
 * the Left chain, the high band the Right (see the "crossover" split in
 * plugin/docs/chain-merge-spec.md). Runs inside the chain stage, at the
 * chain rate (48 kHz × oversampling factor), on the head's one signal.
 *
 * Linkwitz-Riley: each band is a Butterworth filter squared, so both bands
 * sit at -6 dB at the crossover frequency and their sum is an allpass: flat
 * magnitude at every frequency, with the phase rotation of a Butterworth
 * allpass of half the order. The slopes:
 *
 *   12 dB/oct  LR2, (1st-order Butterworth)². The bands are 180° apart, so
 *              the high band leaves inverted (the usual LR2 convention) and
 *              the plain sum is flat.
 *   24 dB/oct  LR4, (2nd-order)². Bands in phase. The default.
 *   48 dB/oct  LR8, (4th-order)². Bands in phase.
 *
 * The high band is allpass(x) − low(x), both from TPT (zero-delay feedback)
 * sections. That is the bilinear image of the analog identity
 * AP − LP_LR = HP_LR, so low + high is the allpass by construction (to float
 * rounding), and the sections stay well behaved under a moving cutoff.
 *
 * The frequency glides (multiplicative, kGlideSeconds): automation and knob
 * drags sweep it per sample without zipper noise. A slope change crossfades
 * the old slope's bands into the new one's over kSlopeFadeSeconds (the
 * incoming filter starts from rest; its warm-up is hidden under the fade).
 * Another change arriving mid-fade waits for that fade to end.
 *
 * Audio thread only; no allocation, no locks.
 */
enum class SplitSlope { db12 = 0, db24 = 1, db48 = 2 };

struct SplitCrossoverParams {
  float frequencyHz = 250.0f;
  SplitSlope slope = SplitSlope::db24;
};

class SplitCrossover {
public:
  static constexpr float kMinHz = 40.0f;
  static constexpr float kMaxHz = 8000.0f;
  static constexpr float kDefaultHz = 250.0f;
  static constexpr int kNumSlopes = 3;
  static constexpr SplitSlope kDefaultSlope = SplitSlope::db24;
  static constexpr double kGlideSeconds = 0.05;
  static constexpr double kSlopeFadeSeconds = 0.03;

  // The splitSlope parameter's choice index (12 / 24 / 48 dB/oct).
  static SplitSlope slopeFromIndex(int choice) {
    return static_cast<SplitSlope>(juce::jlimit(0, kNumSlopes - 1, choice));
  }
  // The order of the Butterworth filter each band squares.
  static int butterworthOrder(SplitSlope which) {
    return which == SplitSlope::db12 ? 1 : which == SplitSlope::db24 ? 2 : 4;
  }
  // Magnitude of each band at `hz` for a split at `crossoverHz`, from the
  // analog prototype. An LR band is a Butterworth of order N squared, so its
  // magnitude is the Butterworth's power response: 1 / (1 + w^2N) for the
  // low band, w^2N / (1 + w^2N) for the high (w = hz / crossoverHz). The two
  // always add up to 1. The TPT sections match it up to the bilinear warp,
  // which is pinned at the crossover frequency.
  static double lowMagnitude(double hz, double crossoverHz, SplitSlope which) {
    return 1.0 / (1.0 + bandRatio(hz, crossoverHz, which));
  }
  static double highMagnitude(double hz, double crossoverHz, SplitSlope which) {
    const double r = bandRatio(hz, crossoverHz, which);
    return r / (1.0 + r);
  }

  SplitCrossover() { setCutoff(kDefaultHz); }

  void prepare(double sampleRate) {
    rate = sampleRate > 0.0 ? sampleRate : 48000.0;
    frequency.reset(rate, kGlideSeconds);
    fadeLength = std::max(1, static_cast<int>(std::lround(kSlopeFadeSeconds * rate)));
    snapTo({frequency.getTargetValue(), slope});
  }

  /** Jump straight to `params` from rest: no glide, no slope fade, filter
      state cleared. Only while the split is out of the signal path or the
      chain output is silent (the chain stage snaps it whenever the split
      comes into use, which always happens under the chain-edit mute). */
  void snapTo(const SplitCrossoverParams& params) {
    const float hz = clampHz(params.frequencyHz);
    frequency.setCurrentAndTargetValue(hz);
    setCutoff(hz);
    slope = params.slope;
    fadeFrom = slope;
    fadeRemaining = 0;
    states.fill({});
  }

  /** Splits `lowInOut` in place: on return it holds the low band, and
      `high` (a separate buffer of `numSamples`) the high band. */
  void process(float* lowInOut, float* high, int numSamples, const SplitCrossoverParams& params) {
    frequency.setTargetValue(clampHz(params.frequencyHz));
    if (params.slope != slope && fadeRemaining == 0) {
      fadeFrom = slope;
      slope = params.slope;
      states[slot(slope)] = {};
      fadeRemaining = fadeLength;
    }
    for (int i = 0; i < numSamples; ++i) {
      if (frequency.isSmoothing())
        setCutoff(frequency.getNextValue());
      const float x = lowInOut[i];
      Bands bands = tick(slope, x);
      if (fadeRemaining > 0) {
        const Bands old = tick(fadeFrom, x);
        const float t =
            1.0f - static_cast<float>(fadeRemaining) / static_cast<float>(fadeLength);
        bands.low = old.low + t * (bands.low - old.low);
        bands.high = old.high + t * (bands.high - old.high);
        --fadeRemaining;
      }
      lowInOut[i] = bands.low;
      high[i] = bands.high;
    }
  }

  // Diagnostics for tests: the cutoff the filters run at right now, and
  // whether a slope change is still fading in.
  float currentFrequency() const { return frequency.getCurrentValue(); }
  bool slopeFading() const { return fadeRemaining > 0; }

private:
  struct Bands {
    float low, high;
  };
  // One TPT state-variable section (Zavalishin / Simper form) at damping
  // k = 1/Q: low-pass out, band-pass on the side for the allpass term
  // x − 2k·band.
  struct Section {
    float ic1 = 0.0f, ic2 = 0.0f;
  };
  struct SectionCoeffs {
    float k = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
  };
  // One TPT one-pole low-pass.
  struct OnePole {
    float s = 0.0f;
  };
  // Every slope's filter memory, so the outgoing slope keeps running warm
  // through a crossfade. Each slope uses its share: LR2 two one-poles, LR4
  // two sections, LR8 five.
  struct State {
    std::array<OnePole, 2> pole;
    std::array<Section, 5> svf;
  };

  static double bandRatio(double hz, double crossoverHz, SplitSlope which) {
    const double w = std::max(hz, 0.0) / std::max(crossoverHz, 1.0e-9);
    return std::pow(w, 2 * butterworthOrder(which));
  }

  static size_t slot(SplitSlope which) { return static_cast<size_t>(which); }

  float clampHz(float hz) const {
    const float top = std::min(kMaxHz, static_cast<float>(rate * 0.45));
    return juce::jlimit(kMinHz, top, std::isfinite(hz) ? hz : kDefaultHz);
  }

  static SectionCoeffs sectionCoeffs(double g, double k) {
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    return {static_cast<float>(k), static_cast<float>(a1), static_cast<float>(a2),
            static_cast<float>(g * a2)};
  }

  void setCutoff(float hz) {
    const double g = std::tan(juce::MathConstants<double>::pi * static_cast<double>(hz) / rate);
    poleG = static_cast<float>(g / (1.0 + g));
    // Butterworth damping: 2nd order √2; 4th order 2cos(π/8) and 2cos(3π/8).
    butter2 = sectionCoeffs(g, juce::MathConstants<double>::sqrt2);
    butter4a = sectionCoeffs(g, 2.0 * std::cos(juce::MathConstants<double>::pi / 8.0));
    butter4b = sectionCoeffs(g, 2.0 * std::cos(3.0 * juce::MathConstants<double>::pi / 8.0));
  }

  static float lowpass(Section& s, const SectionCoeffs& c, float x, float& band) {
    const float v3 = x - s.ic2;
    const float v1 = c.a1 * s.ic1 + c.a2 * v3;
    const float v2 = s.ic2 + c.a2 * s.ic1 + c.a3 * v3;
    s.ic1 = 2.0f * v1 - s.ic1;
    s.ic2 = 2.0f * v2 - s.ic2;
    band = v1;
    return v2;
  }
  static float lowpass(OnePole& p, float g, float x) {
    const float v = (x - p.s) * g;
    const float y = v + p.s;
    p.s = y + v;
    return y;
  }

  Bands tick(SplitSlope which, float x) {
    State& st = states[slot(which)];
    float band = 0.0f, unused = 0.0f;
    switch (which) {
      case SplitSlope::db12: {
        // Allpass of the 1st-order Butterworth: 2·LP1 − x.
        const float lp1 = lowpass(st.pole[0], poleG, x);
        const float low = lowpass(st.pole[1], poleG, lp1);
        return {low, (2.0f * lp1 - x) - low};
      }
      case SplitSlope::db24: {
        const float lp = lowpass(st.svf[0], butter2, x, band);
        const float allpass = x - 2.0f * butter2.k * band;
        const float low = lowpass(st.svf[1], butter2, lp, unused);
        return {low, allpass - low};
      }
      case SplitSlope::db48: {
        // The 4th-order Butterworth is two sections (a, b): low runs
        // a·b·a·b, the allpass a then b.
        const float lpA = lowpass(st.svf[0], butter4a, x, band);
        const float allpassA = x - 2.0f * butter4a.k * band;
        const float lp4 = lowpass(st.svf[1], butter4b, lpA, unused);
        const float lp6 = lowpass(st.svf[2], butter4a, lp4, unused);
        const float low = lowpass(st.svf[3], butter4b, lp6, unused);
        lowpass(st.svf[4], butter4b, allpassA, band);
        const float allpass = allpassA - 2.0f * butter4b.k * band;
        return {low, allpass - low};
      }
    }
    return {x, 0.0f};
  }

  double rate = 48000.0;
  juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> frequency{kDefaultHz};
  float poleG = 0.0f;
  SectionCoeffs butter2, butter4a, butter4b;
  SplitSlope slope = kDefaultSlope;
  SplitSlope fadeFrom = kDefaultSlope;
  int fadeLength = 1;
  int fadeRemaining = 0;
  std::array<State, kNumSlopes> states{};
};
