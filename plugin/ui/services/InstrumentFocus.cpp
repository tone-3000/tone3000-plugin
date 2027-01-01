#include "InstrumentFocus.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "AudioClip.h"

namespace t3k::ui {

namespace {
// 5.86 Hz bins resolve a low B and its overtones. With four overlaps,
// the squared periodic Hann windows sum to 3/2, including at the padded ends.
constexpr int kOrder = 13;
constexpr int kSize = 1 << kOrder;
constexpr int kHop = kSize / 4;
constexpr float kBinHz = static_cast<float>(AudioClip::kSampleRate) / kSize;
constexpr size_t kBins = kSize / 2 + 1;
constexpr float kEpsilon = 1.0e-16f;
constexpr float kGuitarTopHz = 9600.0f;
constexpr float kBassTopHz = 2400.0f;
// Leave space for the outermost neighbours in tonalGain().
static_assert(kGuitarTopHz / kBinHz + 7 < kBins);

using Samples = std::vector<float>;

// Floating-point recordings can exceed full scale. Keep generous headroom
// while preventing corrupt values from overflowing spectral power estimates.
float bounded(float sample) {
  return std::isfinite(sample) ? std::clamp(sample, -16.0f, 16.0f) : 0.0f;
}

float ramp(float low, float high, float value) {
  const float t = std::clamp((value - low) / (high - low), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

float median(float a, float b, float c) {
  return std::clamp(c, std::min(a, b), std::max(a, b));
}

float powerAt(const Samples& spectrum, size_t bin) {
  const float re = spectrum[2 * bin], im = spectrum[2 * bin + 1];
  return re * re + im * im;
}

struct Frame {
  Samples spectrum = Samples(2 * kSize);
  Samples power = Samples(kBins);
  Samples width = Samples(kBins);
};

// Use the original phase of the mono fold. Recover a strongly out-of-phase
// instrument from the difference channel where the fold cancels it out.
void analyse(Frame& frame, const Samples& mid, const Samples& side, int start,
             const Samples& window, Samples& difference, const juce::dsp::FFT& fft) {
  const auto transform = [&](const Samples& input, Samples& spectrum) {
    std::fill(spectrum.begin(), spectrum.end(), 0.0f);
    for (int i = std::max(0, -start); i < std::min(kSize, static_cast<int>(input.size()) - start); ++i) {
      const auto n = static_cast<size_t>(i);
      spectrum[n] = bounded(input[static_cast<size_t>(start + i)]) * window[n];
    }
    fft.performRealOnlyForwardTransform(spectrum.data(), true);
  };
  transform(mid, frame.spectrum);
  if (!side.empty()) transform(side, difference);
  for (size_t k = 0; k < kBins; ++k) {
    const float s = powerAt(difference, k);
    frame.power[k] = powerAt(frame.spectrum, k) + s;
    const float fraction = s / (frame.power[k] + kEpsilon);
    frame.width[k] = std::sqrt(std::min(1.0f, 2.0f * fraction));
    const float recover = ramp(0.75f, 0.97f, fraction);
    for (size_t j = 2 * k; j < 2 * k + 2; ++j)
      frame.spectrum[j] += recover * (difference[j] - frame.spectrum[j]);
  }
}

// Percussion tends to light up a band of adjacent frequencies at once.
// Sustained notes persist in the same bins across time. Compare the two
// estimates with a soft mask, leaving some pick attack in the result.
float tonalGain(const Frame& frame, const Frame& before, const Frame& after, size_t k) {
  const float steady = median(before.power[k], frame.power[k], after.power[k]);
  const auto neighbours = [&](size_t offset) {
    const auto left = k >= offset ? k - offset : offset - k;
    return 0.5f * (frame.power[left] + frame.power[k + offset]);
  };
  const float broad = median(neighbours(3), neighbours(5), neighbours(7));
  return 0.08f + 0.92f * steady / (steady + 0.9f * broad + 0.03f * frame.power[k] + kEpsilon);
}

struct BassNote {
  float bin = 1.0f;
  float confidence = 0.0f;

  // Follow the partials above the fundamental, including a little pitch
  // spread at higher harmonics. Leave room between them for other notes.
  float harmonic(float k) const {
    const float partial = std::max(1.0f, std::round(k / bin));
    const float distance = (k - partial * bin) / (1.2f + 0.005f * k);
    return confidence / (1.0f + distance * distance * distance * distance);
  }
};

// Score low peaks by persistence, centre position and support from their
// first few overtones. Interpolate the pitch before predicting the others.
BassNote bassNote(const Frame& frame, const Frame& before, const Frame& after) {
  BassNote best;
  float bestScore = 0.0f;
  const auto& p = frame.power;
  const float peak = *std::max_element(p.begin(), p.end());
  for (size_t k = 5; static_cast<float>(k) * kBinHz <= 150.0f; ++k) {
    if (p[k] < p[k - 1] || p[k] <= p[k + 1]) continue;
    const float left = std::sqrt(p[k - 1]), centre = std::sqrt(p[k]), right = std::sqrt(p[k + 1]);
    const float curvature = (centre - right) + (centre - left);
    const float bin = static_cast<float>(k) + 0.5f * (right - left) / (curvature + kEpsilon);
    float support = centre;
    for (int h = 2; h <= 5; ++h) {
      const auto partial = static_cast<size_t>(std::round(bin * static_cast<float>(h)));
      support += 0.5f * std::min(centre, std::sqrt(p[partial]));
    }
    const float tonal = tonalGain(frame, before, after, k);
    const float score = support * tonal * (1.0f - 0.7f * frame.width[k]);
    if (score > bestScore) {
      bestScore = score;
      best = {bin, tonal * p[k] / (p[k] + 0.01f * peak + kEpsilon)};
    }
  }
  return best;
}

void mask(Frame& frame, const Frame& before, const Frame& after, InstrumentFocus focus, float stereo) {
  const auto note = bassNote(frame, before, after);
  const bool bass = focus == InstrumentFocus::bass;
  const float topHz = bass ? kBassTopHz : kGuitarTopHz;
  size_t k = 0;
  for (; static_cast<float>(k) * kBinHz < topHz; ++k) {
    const float hz = static_cast<float>(k) * kBinHz;
    const float harmonic = note.harmonic(static_cast<float>(k));
    const float centre = 1.0f - frame.width[k];
    float gain = tonalGain(frame, before, after, k);
    if (bass) {
      // Keep the low register and the upper partials of the tracked note.
      gain *= ramp(16, 30, hz) * (1.0f - ramp(900, topHz, hz));
      gain *= 1.0f - 0.96f * ramp(110, 220, hz) * (1.0f - harmonic);
      gain *= 0.2f + 0.8f * centre;
    } else {
      // Back off the centre (often vocals) only in a genuinely wide mix.
      // Preserve centred guitar too, especially close to its low E.
      gain *= ramp(48, 96, hz) * (1.0f - ramp(5600, topHz, hz));
      gain *= 1.0f - 0.8f * stereo * centre;
      gain *= 1.0f - 0.9f * centre * harmonic * (1.0f - ramp(60, 94, note.bin * kBinHz));
    }
    frame.spectrum[2 * k] *= gain;
    frame.spectrum[2 * k + 1] *= gain;
  }
  std::fill(frame.spectrum.begin() + static_cast<std::ptrdiff_t>(2 * k), frame.spectrum.end(), 0.0f);
}
}  // namespace

bool applyInstrumentFocus(std::vector<float>& mono, const std::vector<float>& side, InstrumentFocus focus) {
  if (focus == InstrumentFocus::fullMix || mono.empty()) return true;
  const juce::ScopedNoDenormals noDenormals;
  const auto energy = [](const Samples& samples) {
    double sum = 0.0;
    for (const float sample : samples) {
      const double value = bounded(sample);
      sum += value * value;
    }
    return sum;
  };
  const double sideEnergy = energy(side);
  const double total = sideEnergy + energy(mono);
  const float stereo = ramp(0.001f, 0.035f, static_cast<float>(sideEnergy / (total + kEpsilon)));

  juce::dsp::FFT fft(kOrder);
  Samples window(kSize), difference(2 * kSize), output(mono.size());
  for (size_t i = 0; i < window.size(); ++i)
    window[i] = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::twoPi * static_cast<float>(i) / kSize);

  // Two hops of look-ahead give independent observations 85 ms away.
  // Only five spectra are resident regardless of clip duration.
  std::array<Frame, 5> ring;
  const auto frame = [&](int n) -> Frame& { return ring[static_cast<size_t>(n) % ring.size()]; };
  const auto start = [](int n) { return n * kHop - (kSize - kHop); };
  const int length = static_cast<int>(mono.size());
  const int count = (length + kSize - 1) / kHop;
  const auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob();
  for (int n = 0; n < count + 2; ++n) {
    if (job != nullptr && job->shouldExit()) return false;
    if (n < count) analyse(frame(n), mono, side, start(n), window, difference, fft);
    if (n < 2) continue;
    const int current = n - 2;
    auto& target = frame(current);
    mask(target, frame(std::max(0, current - 2)), frame(std::min(n, count - 1)), focus, stereo);
    fft.performRealOnlyInverseTransform(target.spectrum.data());
    const int offset = start(current);
    for (int i = std::max(0, -offset); i < std::min(kSize, length - offset); ++i) {
      const auto j = static_cast<size_t>(i);
      output[static_cast<size_t>(offset + i)] += target.spectrum[j] * window[j] * (2.0f / 3.0f);
    }
  }

  // Masking can uncover peaks. Attenuate the whole clip only if necessary,
  // so the WAV encoder never clips and quiet passages stay quiet.
  float peak = 1.0f;
  for (auto& sample : output) {
    if (!std::isfinite(sample)) sample = 0.0f;
    peak = std::max(peak, std::abs(sample));
  }
  if (peak > 1.0f)
    for (auto& sample : output) sample /= peak;
  mono.swap(output);
  return true;
}

}  // namespace t3k::ui
