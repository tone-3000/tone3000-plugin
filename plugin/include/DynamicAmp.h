#pragma once
#include "CaptureGrid.h"
#include "NamEngine.h"
#include <array>
#include <cmath>
#include <memory>

// The layout is immutable and shared across UI snapshots and background loads.
// Positions alone change when a control moves. A null layout is a single NAM.
struct DynamicAmpSettings {
  struct Layout {
    capturegrid::Grid grid;
    juce::var models;
    juce::String manualAxis, json;
    int anchor = -1;
    int id(int i) const { return static_cast<int>(models[i]["id"]); }
  };
  std::shared_ptr<const Layout> layout;
  capturegrid::Settings position{};

  static DynamicAmpSettings make(const juce::var& models, const juce::String& manualAxis,
                                 int activeModelId, juce::String& error);
  static DynamicAmpSettings read(const juce::ValueTree& block, juce::String& error);
  void write(juce::ValueTree& block) const;
  bool matches(const juce::ValueTree& block) const;
  bool references(int modelId) const;
  juce::var toVar(bool loading, const juce::String& error) const;
};

// Each bank retains its own DSP while a replacement builds. The anchor stays
// in ChainBlock::namEngine so disabling the bank resumes a warm single model.
class DynamicAmp {
public:
  using Engines = std::array<std::unique_ptr<NamEngine>, capturegrid::maxCaptures>;
  explicit DynamicAmp(Engines extras, const DynamicAmpSettings& settings);
  juce::String validateAndPrepare(NamEngine& anchor, int blockSize);
  void prepare(int blockSize, double rate);
  void setSlimmableSize(double size);
  void setPosition(const DynamicAmpSettings& settings, bool snap = false);
  int warmupFrames() const;
  bool matchesDrive() const { return matched; }

  // Loader diagnostics only. A negative setting means no independent check.
  struct BlendCheck {
    float setting = -1;
    double relativeError = 0;
  };
  BlendCheck blendCheck() const { return worst; }

  // 'render' is the exact single-NAM calibration, engine and level path.
  // Scratch and output are preallocated. JUCE's non-owning AudioBuffer views
  // have inline channel pointers for the one/two channels used here.
  template <typename Render>
  bool process(juce::AudioBuffer<float>& buffer, NamEngine& anchor,
               juce::LinearSmoothedValue<float>& anchorLevel, Render render) {
    const int channels = buffer.getNumChannels();
    const int capacity = work.getNumSamples();
    if (capacity <= 0)
      return false;
    for (int start = 0; start < buffer.getNumSamples(); start += capacity) {
      const int length = std::min(capacity, buffer.getNumSamples() - start);
      juce::AudioBuffer<float> slice(work.getArrayOfWritePointers(), channels, length);
      for (int ch = 0; ch < channels; ++ch)
        sum.clear(ch, 0, length);
      for (int i = 0; i < count; ++i) {
        auto* engine = engines[i].get();
        for (int ch = 0; ch < channels; ++ch)
          slice.copyFrom(ch, 0, buffer, ch, start, length);
        auto& drive = drives[i];
        if (drive.isSmoothing()) {
          for (int n = 0; n < length; ++n) {
            const float scale = drive.getNextValue();
            for (int ch = 0; ch < channels; ++ch)
              slice.getWritePointer(ch)[n] *= scale;
          }
        } else if (drive.getCurrentValue() != 1.0f) {
          slice.applyGain(drive.getCurrentValue());
        }
        render(slice, engine ? *engine : anchor, engine ? levels[i] : anchorLevel);
        for (int n = 0; n < length; ++n) {
          const float gain = weights[i].getNextValue() * polarity[i];
          for (int ch = 0; ch < channels; ++ch)
            sum.addSample(ch, n, gain * slice.getSample(ch, n));
        }
      }
      for (int ch = 0; ch < channels; ++ch) {
        const auto* mixed = sum.getReadPointer(ch);
        auto* out = buffer.getWritePointer(ch, start);
        for (int n = 0; n < length; ++n) {
          if (!std::isfinite(mixed[n]))
            return false;
          out[n] = mixed[n];
        }
      }
    }
    return true;
  }

private:
  void applyWeights(const capturegrid::Weights& targets, bool snap);
  // Only measured neighbours in a gain sweep have a nonzero offset.
  std::array<capturegrid::Weights, capturegrid::maxCaptures> offsets{};
  std::array<juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative>,
             capturegrid::maxCaptures> drives;
  bool matched = false;
  std::array<int, capturegrid::maxCaptures> order{};
  bool measureDrive = false;
  std::array<float, capturegrid::maxCaptures> sweepValues{};
  BlendCheck worst;
  Engines engines;
  int count;
  std::array<float, capturegrid::maxCaptures> polarity{};
  std::array<juce::LinearSmoothedValue<float>, capturegrid::maxCaptures> weights, levels;
  juce::AudioBuffer<float> work, sum;
};
