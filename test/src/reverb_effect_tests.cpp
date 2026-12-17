#include "ReverbEffect.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

using Audio = juce::AudioBuffer<float>;

Audio impulse(const EffectParams& p, int frames, int channels = 2) {
  ReverbEffect fx;
  fx.prepare(48000);
  Audio audio(channels, frames);
  audio.clear();
  for (int c = 0; c < channels; ++c)
    audio.setSample(c, 0, 1.0f);
  fx.process(audio, p);
  return audio;
}

TEST(ReverbEffectTest, FirstReflectionFollowsPredelayAtEveryChainRate) {
  ReverbEffect fx;
  auto p = defaultEffectParams(ChainEffect::reverb);
  for (int rate : {44100, 48000, 96000, 192000, 384000, 768000}) {
    SCOPED_TRACE(rate);
    for (float ms : {0.0f, 16.0f, 200.0f}) {
      p.fxPredelay = ms;
      fx.prepare(rate);
      const int onset = static_cast<int>(std::round(rate * (ms + 2.0) / 1000.0));
      Audio audio(2, onset + rate / 20);
      audio.clear();
      audio.setSample(0, 0, 1.0f);
      fx.process(audio, p);
      EXPECT_EQ(audio.getMagnitude(0, onset), 0.0f);
      EXPECT_GT(std::abs(audio.getSample(0, onset)), 0.01f);
      EXPECT_EQ(audio.getSample(1, onset), 0.0f);
      EXPECT_GT(audio.getMagnitude(1, onset, rate / 20), 0.0001f);
    }
  }
}

TEST(ReverbEffectTest, LowBandLosesSixtyDecibelsInTheRequestedDecayTime) {
  auto p = defaultEffectParams(ChainEffect::reverb);
  p.fxDamping = 18000.0f;
  for (const auto& settings : {std::pair{0.3f, 1.0f}, std::pair{1.2f, 0.0f},
                               std::pair{2.4f, 0.6f}, std::pair{12.0f, 0.0f}}) {
    p.fxDecay = settings.first;
    p.fxSize = settings.second;
    SCOPED_TRACE(p.fxDecay);
    const int decay = static_cast<int>(std::round(48000.0 * p.fxDecay));
    // Measure two 100 ms windows after the early reflections. Isolate the
    // low band because the damping filter deliberately shortens treble decay.
    constexpr int start = 6720, window = 4800;
    const auto audio = impulse(p, start + window + decay);
    const double k = 1.0 - std::exp(-juce::MathConstants<double>::twoPi * 300.0 / 48000.0);
    double before = 0.0, after = 0.0;
    for (int c = 0; c < 2; ++c) {
      double lp1 = 0.0, lp2 = 0.0;
      for (int i = 0; i < audio.getNumSamples(); ++i) {
        lp1 += k * (audio.getSample(c, i) - lp1);
        lp2 += k * (lp1 - lp2);
        if (i >= start && i < start + window)
          before += lp2 * lp2;
        if (i >= start + decay)
          after += lp2 * lp2;
      }
    }
    ASSERT_GT(before, 0.0);
    ASSERT_GT(after, 0.0);
    EXPECT_NEAR(10.0 * std::log10(before / after), 60.0, 4.0);
  }
}

TEST(ReverbEffectTest, DenseBalancedStereoTailFoldsDownToMono) {
  auto p = defaultEffectParams(ChainEffect::reverb);
  const auto wide = impulse(p, 19200);
  const auto mono = impulse(p, 19200, 1);
  p.fxWidth = 0.0f;
  const auto narrow = impulse(p, 19200);
  double ll = 0.0, rr = 0.0, lr = 0.0;
  int dense = 0;
  for (int i = 7200; i < 19200; ++i) {
    const float l = wide.getSample(0, i), r = wide.getSample(1, i);
    ll += l * l;
    rr += r * r;
    lr += l * r;
    if (std::abs(l) > 1.0e-5f && std::abs(r) > 1.0e-5f)
      ++dense;
    ASSERT_EQ(narrow.getSample(0, i), narrow.getSample(1, i));
    ASSERT_EQ(narrow.getSample(0, i), mono.getSample(0, i));
    ASSERT_NEAR(mono.getSample(0, i), 0.5f * (l + r), 1.0e-7f);
  }
  EXPECT_GT(dense, 10800);
  EXPECT_NEAR(ll / rr, 1.0, 0.3);
  EXPECT_LT(std::abs(lr) / std::sqrt(ll * rr), 0.2);
}

TEST(ReverbEffectTest, DampingSoftensTheTailAndLowCutRejectsBass) {
  const auto treble = [](float cutoff) {
    auto p = defaultEffectParams(ChainEffect::reverb);
    p.fxDamping = cutoff;
    const auto audio = impulse(p, 19200);
    double energy = 0.0;
    for (int i = 7200; i < 19200; ++i) {
      const float slope = audio.getSample(0, i) - audio.getSample(0, i - 1);
      energy += slope * slope;
    }
    return energy;
  };
  EXPECT_LT(treble(900.0f), 0.1 * treble(18000.0f));

  const auto bass = [](float cutoff) {
    ReverbEffect fx;
    fx.prepare(48000);
    auto p = defaultEffectParams(ChainEffect::reverb);
    p.fxLowCut = cutoff;
    Audio audio(1, 19200);
    for (int i = 0; i < 19200; ++i)
      audio.setSample(0, i, std::sin(juce::MathConstants<float>::twoPi * i / 600.0f));
    fx.process(audio, p);
    return audio.getRMSLevel(0, 4800, 14400);
  };
  EXPECT_LT(bass(1500.0f), 0.15f * bass(20.0f));
}

TEST(ReverbEffectTest, EditsCrossfadeAtTheReflectionAndSettleAtTheLatestWidth) {
  ReverbEffect fx;
  fx.prepare(48000);
  auto p = defaultEffectParams(ChainEffect::reverb);
  p.fxPredelay = 0.0f;
  const auto reference = impulse(p, 97);
  Audio audio(2, 96);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  audio.setSample(1, 0, 1.0f);
  fx.process(audio, p);

  // Change taps exactly when the reflection is due. A hard switch loses it.
  p.fxPredelay = 200.0f;
  audio.clear();
  fx.process(audio, p);
  EXPECT_NEAR(audio.getSample(0, 0), reference.getSample(0, 96), 0.0001f);
  p.fxWidth = 0.0f;
  p.fxSize = 1.0f;
  p.fxDecay = 12.0f;
  p.fxPredelay = 1.0f;
  for (int i = 0; i < 32; ++i) {
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    fx.process(audio, p);
  }
  ASSERT_GT(audio.getMagnitude(0, 96), 0.001f);
  for (int i = 0; i < 96; ++i)
    ASSERT_EQ(audio.getSample(0, i), audio.getSample(1, i));
}

TEST(ReverbEffectTest, IndependentNoiseStreamsAreInvariantToBlockBoundaries) {
  ReverbEffect whole, streamed;
  auto p = defaultEffectParams(ChainEffect::reverb);
  whole.prepare(48000);
  streamed.prepare(48000);
  juce::Random random(613);
  Audio audio(2, 24000);
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < audio.getNumSamples(); ++i)
      audio.setSample(c, i, 0.5f * random.nextFloat() - 0.25f);
  Audio reference;
  reference.makeCopyOf(audio);
  whole.process(reference, p);
  for (int i = 0; i < audio.getNumSamples();) {
    const int length = juce::jmin(i % 127 + 1, audio.getNumSamples() - i);
    Audio block(audio.getArrayOfWritePointers(), 2, i, length);
    streamed.process(block, p);
    i += length;
  }
  for (int c = 0; c < 2; ++c) {
    const auto* samples = audio.getReadPointer(c);
    EXPECT_TRUE(std::equal(samples, samples + audio.getNumSamples(), reference.getReadPointer(c)));
    EXPECT_GT(audio.getRMSLevel(c, 12000, 12000), 0.01f);
    EXPECT_LT(audio.getMagnitude(c, 0, 24000), 1.0f);
  }
}

TEST(ReverbEffectTest, ResetReprepareAndLayoutChangesDropAllHistory) {
  ReverbEffect fx;
  fx.prepare(48000);
  auto p = defaultEffectParams(ChainEffect::reverb);
  Audio audio(2, 24000);
  for (int action = 0; action < 4; ++action) {
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    audio.setSample(1, 23999, 1.0f);
    fx.process(audio, p);
    ASSERT_GT(audio.getMagnitude(10000, 10000), 0.0f);
    switch (action) {
      case 0: fx.reset(); break;
      case 1: fx.prepare(48000); break;
      case 2: fx.prepare(96000); break;
      case 3: audio.setSize(1, 24000); break;
    }
    audio.clear();
    fx.process(audio, p);
    EXPECT_EQ(audio.getMagnitude(0, 24000), 0.0f);
  }
}

TEST(ReverbEffectTest, InvalidSamplesAndControlsCannotPoisonTheTail) {
  ReverbEffect fx;
  const auto nan = std::numeric_limits<float>::quiet_NaN();
  const auto inf = std::numeric_limits<float>::infinity();
  auto p = defaultEffectParams(ChainEffect::reverb);
  Audio audio(2, 24000);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  for (double rate : {-1.0, 0.0, static_cast<double>(nan), 1.0e15}) {
    fx.prepare(rate);
    fx.process(audio, p);
    EXPECT_EQ(audio.getSample(0, 0), 1.0f);
  }
  fx.prepare(48000);
  audio.setSample(0, 1, nan);
  audio.setSample(1, 2, inf);
  audio.setSample(1, 3, std::numeric_limits<float>::max());
  p.fxSize = p.fxWidth = p.fxDamping = nan;
  p.fxPredelay = p.fxLowCut = inf;
  p.fxDecay = -100.0f;
  fx.process(audio, p);
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < audio.getNumSamples(); ++i)
      ASSERT_TRUE(std::isfinite(audio.getSample(c, i)));
  EXPECT_GT(audio.getMagnitude(0, 24000), 0.01f);
}

}  // namespace
