#pragma once
#include "CaptureChannels.h"
#include "NamEngine.h"
#include <array>
#include <cmath>
#include <memory>

// The layout is immutable and shared across UI snapshots and background loads.
// Only the selected channel and the dial positions change while a bank plays.
// A null layout is a single NAM. A bank without channels has one unnamed group.
struct DynamicAmpSettings {
  struct Layout {
    capturegrid::Bank bank;
    juce::var models;
    // 'savedAxis' is the project form of 'manualAxis' (see write()).
    juce::String manualAxis, savedAxis, json;
    std::array<juce::String, capturegrid::numAxes> labels;
    int anchor = -1;
    int id(int i) const { return static_cast<int>(models[i]["id"]); }
    juce::String channelName(int c) const {
      return juce::String::fromUTF8(bank.channels[c].name.c_str());
    }
    bool exposes(int axis) const noexcept {
      for (int c = 0; c < bank.groups; ++c)
        if (bank.channels[c].grid.active[axis])
          return true;
      return false;
    }
  };
  std::shared_ptr<const Layout> layout;
  int channel = 0;
  // Every channel keeps its own dials while another one plays.
  std::array<capturegrid::Settings, capturegrid::maxCaptures> positions{};

  const capturegrid::Grid& grid() const { return layout->bank.channels[channel].grid; }
  capturegrid::Settings& position() { return positions[channel]; }
  const capturegrid::Settings& position() const { return positions[channel]; }

  // A new bank. Captions found in the capture names are stored with it.
  static DynamicAmpSettings make(const juce::var& models, const juce::String& manualAxis,
                                 int activeModelId, juce::String& error);
  static DynamicAmpSettings read(const juce::ValueTree& block, juce::String& error);
  // Continue from the bank this one replaces: the selected channel and every
  // dial they share, matched first by capture set and then by name.
  void adopt(const DynamicAmpSettings& playing);
  void write(juce::ValueTree& block) const;
  bool matches(const juce::ValueTree& block) const;
  bool references(int modelId) const;
  juce::var toVar(bool loading, const juce::String& error) const;

private:
  static DynamicAmpSettings parse(const juce::var& models, const juce::String& manualAxis,
                                  int activeModelId, juce::String& error);
};

// Each bank retains its own DSP while a replacement builds. The anchor stays
// in ChainBlock::namEngine so disabling the bank resumes a warm single model.
// Every engine runs on every block, so a channel switch is one more move of
// the weights: two channels sound together only during that 30 ms ramp.
//
// Match Drive and the blend check describe a single sweep. They stay off for
// a bank with channels, whose captures each serve just one of the channels.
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
  // Only a bank whose every capture supports calibrated hand-off can
  // disable Normalize. The caller checks the separately owned anchor.
  bool extrasHaveOutputLevels() const {
    for (const auto& engine : engines) {
      if (!engine) continue;
      if (!engine->hasOutputLevel()) return false;
      const auto dbu = static_cast<float>(engine->getOutputLevel());
      if (!std::isfinite(dbu) || std::abs(dbu) > 60.0f) return false;
    }
    return true;
  }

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
          float gain = weights[i].getNextValue() * polarity[i];
          if (channelled) gain *= channelMix[i].getNextValue();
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
  // The capture each engine is compared with: the anchor within the anchor's
  // channel, and the first capture of any other channel.
  std::array<int, capturegrid::maxCaptures> reference{};
  int anchorRow;
  bool channelled;
  int selectedChannel = -1;
  std::array<juce::LinearSmoothedValue<float>, capturegrid::maxCaptures> channelMix;
  BlendCheck worst;
  Engines engines;
  int count;
  std::array<float, capturegrid::maxCaptures> polarity{};
  std::array<juce::LinearSmoothedValue<float>, capturegrid::maxCaptures> weights, levels;
  juce::AudioBuffer<float> work, sum;
};
