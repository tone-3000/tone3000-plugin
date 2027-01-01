#pragma once

#include "BlockEq.h"
#include "EqMatchCapture.h"

// The saved EQ remains the A side throughout the comparison. A single
// message-thread transaction promotes B, including its running filter state.
// Audio and control calls share the existing chain lock.
class BlockEqMatch {
public:
  void begin(EqMatchCapture::Ptr take) {
    capture = std::move(take);
    // A repeat take may start on the same message-thread turn as Cancel.
    // Finish fading the old preview out before writing any new samples.
    const auto mix = blend.getCurrentValue();
    blend.reset(capture->sampleRate, 0.012);
    blend.setCurrentAndTargetValue(mix);
    blend.setTargetValue(0);
    changed = false;
  }

  bool owns(const EqMatchCapture::Ptr& take) const { return take && capture == take; }
  bool hasChanges() const { return changed; }
  bool busy() const { return capture || blend.isSmoothing(); }

  bool preview(const BlockEq& original, const EqMatchCapture::Changes& db, bool listen) {
    static_assert(BlockEq::kNumBands == std::tuple_size_v<EqMatchCapture::Changes>);
    if (!capture || !capture->completed()) return false;
    for (const auto delta : db)
      if (!std::isfinite(delta) || std::abs(delta) > EqMatchCapture::maxChangeDb) return false;
    // Keep the candidate's delay lines warm across knob moves and A/B
    // switches. No cut, frequency or Q is replaced by a match.
    if (!changed) candidate = original;
    changed = false;
    for (int i = 0; i < BlockEq::kNumBands; ++i) {
      const auto slot = static_cast<size_t>(i);
      auto band = original.getBands()[slot];
      if (band.type == BlockEq::BandType::LowCut || band.type == BlockEq::BandType::HighCut) continue;
      band.gainDb += static_cast<float>(db[slot]);
      candidate.setBand(i, band);
      changed |= std::abs(candidate.getBands()[slot].gainDb - original.getBands()[slot].gainDb) > 0.0001f;
    }
    blend.setTargetValue(listen && changed ? 1.0f : 0.0f);
    return true;
  }

  void finish(BlockEq& original, bool apply) {
    if (apply && changed) {
      // Turn the existing A->B crossfade around so Apply while listening
      // to A also glides to the saved sound.
      std::swap(original, candidate);
      blend.setCurrentAndTargetValue(1.0f - blend.getCurrentValue());
    }
    capture.reset();
    changed = false;
    blend.setTargetValue(0);
  }

  void reset() {
    capture.reset();
    changed = false;
    blend.setCurrentAndTargetValue(0);
  }

  // Both sides hear identical samples and keep running while comparing.
  // The stack-backed view uses JUCE's inline channel-pointer storage.
  void process(BlockEq& original, juce::AudioBuffer<float>& input, juce::uint32 revision) {
    const bool stale = capture && capture->revision != revision;
    if (stale) blend.setTargetValue(0);
    if ((!changed || stale) && !blend.isSmoothing()) {
      if (original.isActive()) original.process(input);
      if (capture && !stale) capture->push(input);
      return;
    }
    constexpr int chunk = 256;
    float scratch[2][chunk];
    float* pointers[]{scratch[0], scratch[1]};
    const int channels = std::min(2, input.getNumChannels());
    for (int offset = 0; offset < input.getNumSamples(); offset += chunk) {
      const int count = std::min(chunk, input.getNumSamples() - offset);
      juce::AudioBuffer<float> a(input.getArrayOfWritePointers(), channels, offset, count);
      juce::AudioBuffer<float> b(pointers, channels, count);
      for (int ch = 0; ch < channels; ++ch) b.copyFrom(ch, 0, a, ch, 0, count);
      if (original.isActive()) original.process(a);
      if (candidate.isActive()) candidate.process(b);
      for (int i = 0; i < count; ++i) {
        const auto mix = blend.getNextValue();
        for (int ch = 0; ch < channels; ++ch) {
          auto& sample = a.getWritePointer(ch)[i];
          sample += (scratch[ch][i] - sample) * mix;
        }
      }
    }
  }

private:
  EqMatchCapture::Ptr capture;
  BlockEq candidate;
  juce::SmoothedValue<float> blend;
  bool changed = false;
};
