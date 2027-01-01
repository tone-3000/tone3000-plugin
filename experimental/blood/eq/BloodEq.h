#pragma once

#include "BlockEq.h"
#include "eq_ffi.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>

// An audio-only adapter. Keep the production band roles and defaults.
// Blood designs the coefficients and applies the active filters in place.
class BloodEq {
 public:
  void prepare(double rate) {
    auto next = *this;
    next.rate_ = rate > 0 ? rate : 48000;
    for (int i = 0; i < BlockEq::kNumBands; ++i)
      next.update(i, bands_[i]);
    next.state_ = {};
    *this = next;
  }

  bool setBand(int i, BlockEq::Band band) {
    if (i < 0 || i >= BlockEq::kNumBands)
      return false;
    band.type = BlockEq::coerceTypeForBand(i, band.type);
    const bool wasFlat = count_ == 0;
    update(i, band);
    bands_[i] = band;
    if (wasFlat && count_)
      state_ = {};
    return true;
  }

  void setEnabled(bool value) {
    if (value && !enabled_)
      state_ = {};
    enabled_ = value;
  }

  void setPre(bool value) {
    if (value != pre_)
      state_ = {};
    pre_ = value;
  }

  void resetToDefault() {
    bands_ = BlockEq::defaultBands();
    enabled_ = true;
    pre_ = false;
    prepare(rate_);
  }

  bool isActive() const { return enabled_ && count_ != 0; }

  // As with BlockEq::process, callers skip the flat and bypassed cases.
  [[nodiscard]] bool process(juce::AudioBuffer<float>& audio) noexcept {
    if (!audio.getNumChannels() || !audio.getNumSamples())
      return true;
    const auto n = static_cast<size_t>(audio.getNumSamples());
    auto* right = audio.getNumChannels() > 1 ? audio.getWritePointer(1) : nullptr;
    // With no second channel and no complete three-stage group, the
    // scalar loop can use the same coefficients and history without an ABI call.
    if (!right && count_ < 3) {
      auto* samples = audio.getWritePointer(0);
      for (int j = 0; j < count_; ++j) {
        const auto band = active_[j];
        const auto* c = coeff_.data() + 5 * band;
        auto& z1 = state_[4 * band];
        auto& z2 = state_[4 * band + 2];
        float a = z1, b = z2;
        for (size_t i = 0; i < n; ++i) {
          const float x = samples[i];
          const float y = c[0] * x + a;
          a = c[1] * x - c[3] * y + b;
          b = c[2] * x - c[4] * y;
          samples[i] = y;
        }
        z1 = a;
        z2 = b;
      }
      return true;
    }
#if defined(T3K_EQ_CLANG_CONTRACT) && (defined(__FMA__) || defined(__aarch64__))
    constexpr auto kernel = t3k_eq_process_fused;
#else
    constexpr auto kernel = t3k_eq_process;
#endif
    if (!kernel(audio.getWritePointer(0), n, right, right ? n : 0, coeff_.data(),
                coeff_.size(), state_.data(), state_.size(), active_.data(), count_)) {
      // A foreign failure may leave partial output. Discard it and its delay state.
      audio.clear();
      state_ = {};
      return false;
    }
    return true;
  }

 private:
  void update(int i, const BlockEq::Band& b) {
    std::array<float, 5> next{};
    const int status = t3k_eq_design(next.data(), next.size(), static_cast<int>(b.type),
                                     b.freqHz, b.gainDb, b.q, rate_);
    if (!status)
      throw std::runtime_error("Blood EQ coefficient calculation failed");
    std::copy(next.begin(), next.end(), coeff_.begin() + i * 5);
    enabledBand_[i] = status == 2;
    count_ = 0;
    for (int j = 0; j < BlockEq::kNumBands; ++j)
      if (enabledBand_[j])
        active_[count_++] = static_cast<uint8_t>(j);
  }

  std::array<BlockEq::Band, BlockEq::kNumBands> bands_ = BlockEq::defaultBands();
  std::array<float, 5 * BlockEq::kNumBands> coeff_{};
  std::array<float, 4 * BlockEq::kNumBands> state_{};
  std::array<bool, BlockEq::kNumBands> enabledBand_{};
  std::array<uint8_t, BlockEq::kNumBands> active_{};
  uint8_t count_ = 0;
  bool enabled_ = true, pre_ = false;
  double rate_ = 48000;
};
