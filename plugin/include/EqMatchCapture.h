#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cmath>
#include <memory>

// One bounded, single-use take. The UI allocates it before taking the chain
// lock. Audio is the sole writer until it publishes the last frame. Only
// then can the worker read the two channels (mono is duplicated).
class EqMatchCapture {
public:
  using Ptr = std::shared_ptr<EqMatchCapture>;
  using Changes = std::array<double, 6>;
  static constexpr int seconds = 3;
  static constexpr double maxChangeDb = 9;

  // `matchRevision`: see TONE3000Processor::getEqMatchRevision.
  EqMatchCapture(double rate, juce::uint32 matchRevision)
      : sampleRate(rate), revision(matchRevision),
        frames(rate >= 8000 && rate <= 1536000 ? juce::roundToInt(rate * seconds) : 0),
        audio(2, frames) {}

  const double sampleRate;
  const juce::uint32 revision;
  const int frames;

  void push(const juce::AudioBuffer<float>& input) noexcept {
    const auto start = written.load(std::memory_order_relaxed);
    const int count = std::min(frames - start, input.getNumSamples());
    if (count <= 0 || input.getNumChannels() == 0) return;
    for (int ch = 0; ch < 2; ++ch)
      audio.copyFrom(ch, start, input, std::min(ch, input.getNumChannels() - 1), 0, count);
    written.store(start + count, std::memory_order_release);
  }

  int size() const { return written.load(std::memory_order_acquire); }
  const juce::AudioBuffer<float>* completed() const {
    return frames > 0 && size() == frames ? &audio : nullptr;
  }

private:
  juce::AudioBuffer<float> audio;
  std::atomic<int> written{0};
};
