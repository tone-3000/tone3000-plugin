#pragma once

#include <juce_dsp/juce_dsp.h>
#include "CabSettings.h"
#include "ChainDomain.h"
#include "IrTail.h"

namespace t3k {

// B always names a validated WAV in the local model stash. Its reserved
// cache slot cannot collide with positive local or catalog model ids.
struct CabSource {
  static constexpr int cacheId = -1;
  juce::String name, url, gear;
  bool present() const { return url.isNotEmpty(); }
  static CabSource read(const juce::ValueTree& block) {
    const auto mixer = block.getChildWithName("CabMixer");
    return {mixer["name"].toString(), mixer["url"].toString(), mixer["gear"].toString()};
  }
};

// Both branches use the regular mono/stereo convolution loader, including
// the optional worker for reverb tails. A loader result transfers ownership
// to the second branch without rebuilding anything on the audio thread.
struct IrKernel {
  std::unique_ptr<juce::dsp::Convolution> convolverMono, convolverStereo;
  std::unique_ptr<IrTail> irTailMono, irTailStereo;
  int irNumChannels = 1;
  int irLengthBaseSamples = 0;
  bool irIsLongByLength = false;
  float irNormalizationGainLinear = 1.0f;

  void prepare(const juce::dsp::ProcessSpec& spec) {
    convolverMono->prepare(spec);
    if (convolverStereo) convolverStereo->prepare(spec);
  }

  void reset() {
    for (auto* engine : {convolverMono.get(), convolverStereo.get()})
      if (engine) engine->reset();
    for (auto* tail : {irTailMono.get(), irTailStereo.get()})
      if (tail) tail->reset();
  }
};

// Allocated only for a dual IR. Both paths stay warm at the blend endpoints.
// All delay storage and the second input buffer are prepared off the RT path.
class CabMixer {
  using Params = CabSettings;
  static constexpr float kSamplesPerMs = static_cast<float>(kChainBaseSampleRate / 1000.0);
  static constexpr int kMaxDelay = static_cast<int>(kSamplesPerMs * Params::maxDelayMs);

  static void targetValue(juce::LinearSmoothedValue<float>& smoother, float value, bool initial) {
    if (initial)
      smoother.setCurrentAndTargetValue(value);
    else
      smoother.setTargetValue(value);
  }

  // One-pole cuts. Smooth coefficients and the bypass crossfade independently
  // so moving a cutoff through Off never splices a filter's stale state.
  struct Cut {
    juce::LinearSmoothedValue<float> coefficient, wet;
    float history[2]{};

    void reset() {
      history[0] = history[1] = 0.0f;
      coefficient.reset(kChainBaseSampleRate, 0.01);
      wet.reset(kChainBaseSampleRate, 0.01);
    }
    void target(double hz, bool enabled, bool initial) {
      // Trapezoidal integrator, prewarped for the requested cutoff.
      const double g = std::tan(juce::MathConstants<double>::pi * hz / kChainBaseSampleRate);
      targetValue(coefficient, static_cast<float>(g / (1.0 + g)), initial);
      targetValue(wet, enabled ? 1.0f : 0.0f, initial);
    }
    void process(float* samples, int channels, bool highPass) {
      const auto a = coefficient.getNextValue();
      const auto mix = wet.getNextValue();
      for (int c = 0; c < channels; ++c) {
        const float delta = a * (samples[c] - history[c]);
        const float low = delta + history[c];
        history[c] = low + delta;
        samples[c] -= mix * (highPass ? low : samples[c] - low);
      }
    }
  };

  struct Path {
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> line{kMaxDelay};
    juce::LinearSmoothedValue<float> delay, gain[2];
    Cut low, high;
    bool initial = true;

    void reset() {
      initial = true;
      line.reset();
      low.reset();
      high.reset();
      delay.reset(kChainBaseSampleRate, 0.01);
      for (auto& g : gain) g.reset(kChainBaseSampleRate, 0.01);
    }
    void target(const Params::Strip& p, float weight, bool stereo) {
      const float level = juce::Decibels::decibelsToGain((p[Params::level] - 0.5f) * 48.0f);
      const float amplitude = (p[Params::invert] > 0.5f ? -level : level) * weight;
      const float pan = stereo ? 2.0f * p[Params::pan] - 1.0f : 0.0f;
      targetValue(gain[0], amplitude * (1.0f - std::max(0.0f, pan)), initial);
      targetValue(gain[1], amplitude * (1.0f + std::min(0.0f, pan)), initial);
      targetValue(delay, kMaxDelay * p[Params::delay], initial);
      low.target(Params::lowHz(p[Params::lowCut]), p[Params::lowCut] > 0.0f, initial);
      high.target(Params::highHz(p[Params::highCut]), p[Params::highCut] < 1.0f, initial);
      initial = false;
    }
    void process(const juce::dsp::AudioBlock<float>& block) {
      const int channels = static_cast<int>(block.getNumChannels());
      for (size_t i = 0; i < block.getNumSamples(); ++i) {
        const float samples = delay.getNextValue();
        float data[2]{};
        for (int c = 0; c < channels; ++c) {
          line.pushSample(c, block.getChannelPointer(static_cast<size_t>(c))[i]);
          data[c] = line.popSample(c, samples);
        }
        low.process(data, channels, true);
        high.process(data, channels, false);
        for (int c = 0; c < channels; ++c)
          block.getChannelPointer(static_cast<size_t>(c))[i] = data[c] * gain[c].getNextValue();
      }
    }
  };
  Path a, b;
  juce::AudioBuffer<float> scratch;

public:
  IrKernel second;
  bool longB = false;
  int preparedIrBlockSize = 0;
  int capacity() const { return scratch.getNumSamples(); }

  void prepare(int maxFrames) {
    scratch.setSize(2, maxFrames);
    const juce::dsp::ProcessSpec spec{kChainBaseSampleRate, static_cast<juce::uint32>(maxFrames), 2};
    a.line.prepare(spec);
    b.line.prepare(spec);
    reset();
  }
  void reset() {
    a.reset();
    b.reset();
    second.reset();
  }
  void resetA() { a.reset(); }

  static int addedTail(const Params::Strip& p) {
    return static_cast<int>(std::ceil(kMaxDelay * p[Params::delay]));
  }

  template <typename Convolve>
  void process(juce::dsp::AudioBlock<float>& block, const Params& params, bool stereo,
               float normalizationA, bool longA, Convolve convolve) {
    auto other = juce::dsp::AudioBlock<float>(scratch)
                     .getSubsetChannelBlock(0, block.getNumChannels())
                     .getSubBlock(0, block.getNumSamples());
    other.copyFrom(block);
    convolve(block, other, second);
    // Each IR has its own normalization and short-cab pad. Linear weights
    // preserve the output level for identical, in-phase captures.
    const float pad = juce::Decibels::decibelsToGain(-18.0f);
    a.target(params.strips[0], (1.0f - params.blend) * normalizationA * (longA ? 1.0f : pad), stereo);
    b.target(params.strips[1], params.blend * second.irNormalizationGainLinear * (longB ? 1.0f : pad), stereo);
    a.process(block);
    b.process(other);
    block.add(other);
  }
};

}  // namespace t3k
