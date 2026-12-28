#include "LoudnessMatch.h"

namespace {

// The K-weighting pre-filter of ITU-R BS.1770-4, as its two analog
// prototypes so the curve is the same at every host rate (the
// recommendation tabulates coefficients for 48 kHz only; these are the
// designs they come from, and reproduce them there).
constexpr double kShelfHz = 1681.974450955533;
constexpr double kShelfDb = 3.999843853973347;
constexpr double kShelfQ = 0.7071752369554196;
constexpr double kHighpassHz = 38.13547087602444;
constexpr double kHighpassQ = 0.5003270373238773;

// Hosts can run rates that put a corner above Nyquist (clap-validator
// probes 1234.5678 Hz), where the bilinear design is unstable. Pinned just
// under it the curve is wrong but the filter is not, as for the tone stack.
double warped(double hz, double sampleRate) {
  return std::tan(juce::MathConstants<double>::pi * std::min(hz, sampleRate * 0.45) / sampleRate);
}

}  // namespace

void LoudnessMatch::prepare(double newSampleRate) {
  sampleRate = newSampleRate > 0.0 ? newSampleRate : 48000.0;
  hopSize = std::max(1, static_cast<int>(std::lround(kHopSeconds * sampleRate)));
  holdSamples = std::max(1, static_cast<int>(std::lround(kInputHoldSeconds * sampleRate)));

  {
    const double k = warped(kShelfHz, sampleRate);
    const double vh = std::pow(10.0, kShelfDb / 20.0);
    const double vb = std::pow(vh, 0.4996667741545416);
    const double a0 = 1.0 + k / kShelfQ + k * k;
    shelf.b0 = (vh + vb * k / kShelfQ + k * k) / a0;
    shelf.b1 = 2.0 * (k * k - vh) / a0;
    shelf.b2 = (vh - vb * k / kShelfQ + k * k) / a0;
    shelf.a1 = 2.0 * (k * k - 1.0) / a0;
    shelf.a2 = (1.0 - k / kShelfQ + k * k) / a0;
  }
  {
    const double k = warped(kHighpassHz, sampleRate);
    const double a0 = 1.0 + k / kHighpassQ + k * k;
    // The recommendation leaves this numerator at (1, -2, 1), unnormalised.
    highpass.b0 = 1.0;
    highpass.b1 = -2.0;
    highpass.b2 = 1.0;
    highpass.a1 = 2.0 * (k * k - 1.0) / a0;
    highpass.a2 = (1.0 - k / kHighpassQ + k * k) / a0;
  }

  // A window caught by a re-prepare was measured at another rate: start it
  // over rather than mix hop sizes.
  int running = static_cast<int>(Phase::Listening);
  phase_.compare_exchange_strong(running, static_cast<int>(Phase::Armed), std::memory_order_acq_rel);
}

LoudnessMatch::Decision LoudnessMatch::decide(double referenceLufs, const Reading& reading) noexcept {
  Decision d;
  const float wanted = static_cast<float>(referenceLufs - reading.loudnessLufs);
  const float headroom = kCeilingDb - reading.peakDb;
  d.headroomLimited = wanted > headroom;
  const float safe = d.headroomLimited ? headroom : wanted;
  d.rangeLimited = std::abs(safe) > kTrimRangeDb;
  float trimDb = snapTrim(safe);
  // Nearest can round above the ceiling, even when the requested gain
  // just fits. Take the next lower legal step before notifying the host.
  if (reading.clipsAfter(trimDb) && trimDb > -kTrimRangeDb) {
    trimDb = snapTrim(trimDb - 1.0f / kTrimStepsPerDb);
    d.headroomLimited = true;
  }
  d.setAppliedTrim(trimDb, referenceLufs, reading);
  return d;
}

void LoudnessMatch::arm() noexcept {
  blocksCollected.store(0, std::memory_order_relaxed);
  phase_.store(static_cast<int>(Phase::Armed), std::memory_order_release);
}

float LoudnessMatch::progress() const noexcept {
  return juce::jlimit(0.0f, 1.0f,
                      static_cast<float>(blocksCollected.load(std::memory_order_relaxed)) /
                          static_cast<float>(kBlocksNeeded));
}

bool LoudnessMatch::takeReading(Reading& out) noexcept {
  int measured = static_cast<int>(Phase::Measured);
  if (phase_.load(std::memory_order_acquire) != measured)
    return false;
  out = published;
  // Handed over only if the stage really went from Measured to Idle here: a
  // cancel or a new window in between owns the phase, and the reading is
  // not for the caller to apply.
  return phase_.compare_exchange_strong(measured, static_cast<int>(Phase::Idle),
                                        std::memory_order_acq_rel);
}

bool LoudnessMatch::takeTimeout() noexcept {
  int timedOut = static_cast<int>(Phase::TimedOut);
  return phase_.compare_exchange_strong(timedOut, static_cast<int>(Phase::Idle),
                                        std::memory_order_acq_rel);
}

bool LoudnessMatch::listening() noexcept {
  int current = phase_.load(std::memory_order_acquire);
  if (current == static_cast<int>(Phase::Armed)) {
    resetWindow();
    // A cancel that landed in between wins: the window stays closed.
    return phase_.compare_exchange_strong(current, static_cast<int>(Phase::Listening),
                                          std::memory_order_acq_rel);
  }
  return current == static_cast<int>(Phase::Listening);
}

void LoudnessMatch::resetWindow() noexcept {
  for (auto& channel : channels)
    channel = {};
  for (auto& hop : hops)
    hop = {};
  numBlocks = 0;
  hopsSeen = 0;
  hopFill = 0;
  hopEnergy = 0.0;
  hopPeak = 0.0f;
  inputPlayed.fill(false);
  inputHold = 0;
  peak = 0.0f;
  windowTrim = 0.0f;
  blocksCollected.store(0, std::memory_order_relaxed);
}

void LoudnessMatch::holdOff() noexcept {
  if (phase_.load(std::memory_order_acquire) == static_cast<int>(Phase::Listening))
    resetWindow();
}

void LoudnessMatch::noteInput(const juce::AudioBuffer<float>& input) noexcept {
  if (!listening())
    return;
  const int numSamples = input.getNumSamples();
  const int numChannels = juce::jmin(input.getNumChannels(), kMaxChannels);
  int offset = 0;
  for (int hop = hopsSeen; offset < numSamples && hop < kTimeoutHops; ++hop) {
    const int chunk = std::min(numSamples - offset, hopSize - (hop == hopsSeen ? hopFill : 0));
    // Measure the hold from the last played sample, independent of where
    // the host split this hop across callbacks.
    int last = -1;
    for (int ch = 0; ch < numChannels; ++ch) {
      const auto* x = input.getReadPointer(ch, offset);
      for (int i = chunk - 1; i > last; --i) {
        if (std::abs(x[i]) >= kInputFloor) {
          last = i;
          break;
        }
      }
    }
    if (last >= 0 || inputHold > 0)
      inputPlayed[static_cast<size_t>(hop)] = true;
    inputHold = std::max(0, (last >= 0 ? last + holdSamples : inputHold) - chunk);
    offset += chunk;
  }
}

void LoudnessMatch::measure(const juce::AudioBuffer<float>& output, float trimInOutput) noexcept {
  if (!listening())
    return;
  const int numSamples = output.getNumSamples();
  const int numChannels = juce::jmin(output.getNumChannels(), kMaxChannels);
  if (numSamples <= 0 || numChannels <= 0)
    return;

  // One window, one trim: what it has gathered through another is another
  // level's worth and goes.
  const float trim = trimInOutput > 0.0f ? trimInOutput : 1.0f;
  if (trim != windowTrim) {
    if (windowTrim != 0.0f)
      resetWindow();
    windowTrim = trim;
  }
  const double untrim = 1.0 / static_cast<double>(trim);
  // A one-channel bus plays on both speakers (see the class comment).
  const double channelWeight = numChannels == 1 ? 2.0 : 1.0;

  int offset = 0;
  while (offset < numSamples) {
    const int chunk = juce::jmin(numSamples - offset, hopSize - hopFill);
    for (int ch = 0; ch < numChannels; ++ch) {
      const float* x = output.getReadPointer(ch, offset);
      Channel& c = channels[static_cast<size_t>(ch)];
      double energy = 0.0;
      float chunkPeak = 0.0f;
      for (int i = 0; i < chunk; ++i) {
        chunkPeak = std::max(chunkPeak, std::abs(x[i]));
        const double in = static_cast<double>(x[i]) * untrim;
        const double shelved = shelf.b0 * in + c.shelf1;
        c.shelf1 = shelf.b1 * in - shelf.a1 * shelved + c.shelf2;
        c.shelf2 = shelf.b2 * in - shelf.a2 * shelved;
        const double weighted = highpass.b0 * shelved + c.highpass1;
        c.highpass1 = highpass.b1 * shelved - highpass.a1 * weighted + c.highpass2;
        c.highpass2 = highpass.b2 * shelved - highpass.a2 * weighted;
        energy += weighted * weighted;
      }
      hopEnergy += channelWeight * energy;
      hopPeak = std::max(hopPeak, chunkPeak * static_cast<float>(untrim));
    }
    hopFill += chunk;
    offset += chunk;
    if (hopFill >= hopSize && !finishHop())
      return;
  }
}

bool LoudnessMatch::finishHop() noexcept {
  hops[static_cast<size_t>(hopsSeen % kHopsPerBlock)] =
      {hopEnergy, inputPlayed[static_cast<size_t>(hopsSeen)]};
  ++hopsSeen;
  // Every hop's peak counts, played or not: a reverb's late reflection or a
  // long IR's tail peaks after the instrument has gone quiet, and headroom
  // is about the loudest sample the trim will ever scale.
  peak = std::max(peak, hopPeak);
  hopEnergy = 0.0;
  hopPeak = 0.0f;
  hopFill = 0;

  // The block ending on this hop counts when the player played through all
  // of it and it clears the absolute gate.
  if (hopsSeen >= kHopsPerBlock) {
    double energy = 0.0;
    bool played = true;
    for (const auto& hop : hops) {
      energy += hop.energy;
      played = played && hop.played;
    }
    const double meanSquare = energy / (static_cast<double>(kHopsPerBlock) * hopSize);
    if (played && loudnessOf(meanSquare) > kAbsoluteGateLufs) {
      blocks[static_cast<size_t>(numBlocks++)] = meanSquare;
      blocksCollected.store(numBlocks, std::memory_order_relaxed);
    }
  }

  if (numBlocks >= kBlocksNeeded) {
    publish();
    return false;
  }
  if (hopsSeen >= kTimeoutHops) {
    int running = static_cast<int>(Phase::Listening);
    phase_.compare_exchange_strong(running, static_cast<int>(Phase::TimedOut),
                                   std::memory_order_acq_rel);
    return false;
  }
  return true;
}

void LoudnessMatch::publish() noexcept {
  double sum = 0.0;
  for (int i = 0; i < numBlocks; ++i)
    sum += blocks[static_cast<size_t>(i)];
  const double ungated = sum / std::max(1, numBlocks);

  // The relative gate: blocks more than 10 LU under the mean (the rests
  // inside a phrase) leave the average.
  const double threshold = ungated * std::pow(10.0, -kRelativeGateLu / 10.0);
  double gatedSum = 0.0;
  int gated = 0;
  for (int i = 0; i < numBlocks; ++i) {
    if (blocks[static_cast<size_t>(i)] > threshold) {
      gatedSum += blocks[static_cast<size_t>(i)];
      ++gated;
    }
  }

  published.loudnessLufs = loudnessOf(gated > 0 ? gatedSum / gated : ungated);
  published.peakDb = juce::Decibels::gainToDecibels(peak, -120.0f);
  // Published by the flip; a cancel or a re-arm that landed first wins.
  int running = static_cast<int>(Phase::Listening);
  phase_.compare_exchange_strong(running, static_cast<int>(Phase::Measured),
                                 std::memory_order_acq_rel);
}
