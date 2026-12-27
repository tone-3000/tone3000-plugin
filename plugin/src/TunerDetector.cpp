#include "TunerDetector.h"
#include <cmath>

namespace {
// Neighboring lags share the current sample. Keep the accumulators small enough
// for the compiler to vectorize the inner loop across independent differences.
constexpr int kLagGroup = 32;
}

TunerDetector::TunerDetector() {
  ring.resize(kRingSize, 0.0f);
  // Sized for the largest decimation up front so prepare() never
  // reallocates under the message thread's analyze().
  rawWindow.resize(kWindowSize * kMaxDecimation, 0.0f);
  // Pad the last group so all lanes can read a full integration window.
  window.resize(kWindowSize + kLagGroup - 1, 0.0);
  yin.resize(kWindowSize / 2, 0.0f);
}

void TunerDetector::prepare(double newSampleRate) {
  sampleRate = newSampleRate > 0.0 ? newSampleRate : 48000.0;
  // ÷4 at 44.1/48 kHz, ÷8 at 96 kHz, ÷16 at 192 kHz: the decimated rate
  // stays near kTargetAnalysisRate so kMinFrequency always fits the YIN
  // lag range (a fixed factor would lose bass low E above 96 kHz).
  decimation = juce::jlimit(1, kMaxDecimation,
                            juce::roundToInt(sampleRate / kTargetAnalysisRate));
  std::fill(ring.begin(), ring.end(), 0.0f);
  lastFrequency = 0.0;
  lastConfidence = 0.0;
  lastLevelDb = -120.0;
}

void TunerDetector::pushSamples(const float* samples, int numSamples) {
  int pos = writePos.load(std::memory_order_relaxed);
  for (int i = 0; i < numSamples; ++i) {
    ring[static_cast<size_t>(pos)] = samples[i];
    pos = (pos + 1) & (kRingSize - 1);
  }
  writePos.store(pos, std::memory_order_release);
}

juce::var TunerDetector::getReading() {
  const auto now = juce::Time::getMillisecondCounter();
  if (static_cast<juce::int64>(now) - lastAnalysisMs >= kAnalysisIntervalMs) {
    lastAnalysisMs = static_cast<juce::int64>(now);
    analyze();
  }

  auto* obj = new juce::DynamicObject();
  obj->setProperty("frequency", lastFrequency);
  obj->setProperty("confidence", lastConfidence);
  obj->setProperty("level", lastLevelDb);
  return juce::var(obj);
}

void TunerDetector::analyze() {
  const int rawCount = kWindowSize * decimation;

  // Copy the most recent rawCount samples out of the ring (newest last).
  const int endPos = writePos.load(std::memory_order_acquire);
  int start = (endPos - rawCount) & (kRingSize - 1);
  for (int i = 0; i < rawCount; ++i) {
    rawWindow[static_cast<size_t>(i)] = ring[static_cast<size_t>((start + i) & (kRingSize - 1))];
  }

  // Decimate by averaging groups of `decimation` samples. The averaging acts
  // as a crude low-pass, which is plenty for fundamentals below ~1.5 kHz.
  double sumSquares = 0.0;
  for (int i = 0; i < kWindowSize; ++i) {
    float acc = 0.0f;
    for (int d = 0; d < decimation; ++d)
      acc += rawWindow[static_cast<size_t>(i * decimation + d)];
    const float s = acc / static_cast<float>(decimation);
    window[static_cast<size_t>(i)] = s;
    sumSquares += static_cast<double>(s) * static_cast<double>(s);
  }

  const double rms = std::sqrt(sumSquares / kWindowSize);
  lastLevelDb = rms > 1.0e-9 ? 20.0 * std::log10(rms) : -120.0;

  if (lastLevelDb < kSilenceDb) {
    lastFrequency = 0.0;
    lastConfidence = 0.0;
    return;
  }

  const double decimatedRate = sampleRate / decimation;
  const int tauMax =
      juce::jmin(static_cast<int>(decimatedRate / kMinFrequency), kWindowSize / 2 - 1);
  const int tauMin = juce::jmax(2, static_cast<int>(decimatedRate / kMaxFrequency));

  // YIN difference function + cumulative mean normalized difference.
  const int integrationLength = kWindowSize - tauMax;
  yin[0] = 1.0f;
  double runningSum = 0.0;
  int bestTau = -1;
  for (int first = 1; first <= tauMax && bestTau < 0; first += kLagGroup) {
    // Independent lags can run in parallel without reordering the sum for any lag.
    double diff[kLagGroup]{};
    for (int i = 0; i < integrationLength; ++i) {
      const double sample = window[static_cast<size_t>(i)];
      const auto* delayed = window.data() + i + first;
      for (int j = 0; j < kLagGroup; ++j) {
        const double delta = sample - delayed[j];
        diff[j] += delta * delta;
      }
    }

    const int count = juce::jmin(kLagGroup, tauMax - first + 1);
    for (int j = 0; j < count; ++j) {
      const int tau = first + j;
      runningSum += diff[j];
      const float value = runningSum > 0.0 ? static_cast<float>(diff[j] * tau / runningSum) : 1.0f;
      yin[static_cast<size_t>(tau)] = value;

      // The next point confirms the first dip and supplies its interpolation neighbor.
      const float previous = yin[static_cast<size_t>(tau - 1)];
      if (tau > tauMin && previous < kYinThreshold && value >= previous) {
        bestTau = tau - 1;
        break;
      }
    }
  }
  if (bestTau < 0 && tauMax >= tauMin && yin[static_cast<size_t>(tauMax)] < kYinThreshold)
    bestTau = tauMax;

  if (bestTau < 0) {
    // Fall back to the global minimum if it is at least somewhat periodic.
    float minValue = 1.0f;
    for (int tau = tauMin; tau <= tauMax; ++tau) {
      if (yin[static_cast<size_t>(tau)] < minValue) {
        minValue = yin[static_cast<size_t>(tau)];
        bestTau = tau;
      }
    }
    if (minValue > 0.3f) {
      lastFrequency = 0.0;
      lastConfidence = 0.0;
      return;
    }
  }

  // Parabolic interpolation around the minimum for sub-sample precision.
  double refinedTau = bestTau;
  if (bestTau > tauMin && bestTau < tauMax) {
    const double y0 = yin[static_cast<size_t>(bestTau - 1)];
    const double y1 = yin[static_cast<size_t>(bestTau)];
    const double y2 = yin[static_cast<size_t>(bestTau + 1)];
    const double denom = y0 - 2.0 * y1 + y2;
    if (std::abs(denom) > 1.0e-12)
      refinedTau = bestTau + 0.5 * (y0 - y2) / denom;
  }

  lastFrequency = decimatedRate / refinedTau;
  lastConfidence = juce::jlimit(0.0, 1.0, 1.0 - static_cast<double>(yin[static_cast<size_t>(bestTau)]));
}
