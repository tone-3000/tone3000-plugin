// BlockEq::process runs both channels at once and up to three bands per pass.
// Compare that schedule with one filter per band on each channel.
#include "BlockEq.h"

#include <gtest/gtest.h>

#include <array>
#include <random>
#include <utility>

TEST(BlockEqTest, GroupedBandsMatchSingleMonoBands) {
  using Type = BlockEq::BandType;
  constexpr std::array<BlockEq::Band, BlockEq::kNumBands> kBands{{
      {Type::LowCut, 78.0f, 0.0f, 0.71f},
      {Type::Bell, 245.0f, -4.5f, 1.15f},
      {Type::Bell, 630.0f, 2.0f, 0.8f},
      {Type::Bell, 1650.0f, 3.5f, 1.3f},
      {Type::Bell, 3590.0f, -3.0f, 2.2f},
      {Type::HighShelf, 8200.0f, -4.0f, 0.76f},
  }};
  constexpr std::pair<int, int> kBlocks[] = {{2, 64}, {1, 31}, {2, 1}, {1, 1}, {2, 127}, {2, 64}};
  std::mt19937 rng(23);
  std::uniform_real_distribution<float> noise(-0.25f, 0.25f);

  for (int mask = 1; mask < (1 << BlockEq::kNumBands); ++mask) {
    SCOPED_TRACE(mask);
    BlockEq eq;
    std::array<std::array<BlockEq, BlockEq::kNumBands>, 2> single;  // [channel][band]
    for (int band = 0; band < BlockEq::kNumBands; ++band) {
      if (!(mask & (1 << band)))
        continue;
      const auto index = static_cast<size_t>(band);
      ASSERT_TRUE(eq.setBand(band, kBands[index]));
      for (auto& channel : single)
        ASSERT_TRUE(channel[index].setBand(band, kBands[index]));
    }

    // The mono blocks in between must leave the right channel's state alone.
    for (const auto& [channels, frames] : kBlocks) {
      juce::AudioBuffer<float> actual(channels, frames);
      std::array<juce::AudioBuffer<float>, 2> expected;
      for (int ch = 0; ch < channels; ++ch) {
        auto& mono = expected[static_cast<size_t>(ch)];
        mono.setSize(1, frames);
        for (int i = 0; i < frames; ++i) {
          const float x = noise(rng);
          mono.setSample(0, i, x);
          actual.setSample(ch, i, x);
        }
        for (auto& band : single[static_cast<size_t>(ch)])
          if (band.isActive())
            band.process(mono);
      }
      eq.process(actual);
      for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < frames; ++i)
          ASSERT_NEAR(actual.getSample(ch, i), expected[static_cast<size_t>(ch)].getSample(0, i),
                      1.0e-5f)
              << "channel " << ch << " sample " << i;
    }
  }
}
