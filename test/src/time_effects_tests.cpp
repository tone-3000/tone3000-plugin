#include "TimeEffects.h"

#include <gtest/gtest.h>
#include <cmath>
#include <limits>

namespace {

using Audio = juce::AudioBuffer<float>;

void stream(TimeEffects& fx, Audio& audio, const EffectParams& params, int blockSize) {
  for (int i = 0; i < audio.getNumSamples(); i += blockSize) {
    Audio block(audio.getArrayOfWritePointers(), audio.getNumChannels(), i,
                juce::jmin(blockSize, audio.getNumSamples() - i));
    fx.process(block, params);
  }
}

TEST(ChainEffectTest, NamesAndDefaultsMatchTheBlockType) {
  for (auto kind : {ChainEffect::delay, ChainEffect::flanger, ChainEffect::none})
    EXPECT_EQ(effectFromString(effectToString(kind)), kind);
  EXPECT_EQ(effectFromString("unused"), ChainEffect::none);
  EXPECT_TRUE(effectToString(ChainEffect::none).isEmpty());
  EXPECT_TRUE(effectToString(ChainEffect::delay) == "delay");
  EXPECT_TRUE(effectToString(ChainEffect::flanger) == "flanger");
  const auto delay = defaultEffectParams(ChainEffect::delay);
  EXPECT_EQ(delay.fxTime, 375.0f);
  EXPECT_EQ(delay.fxFeedback, 0.35f);
  EXPECT_EQ(defaultEffectMix(ChainEffect::delay), 0.25f);
  const auto flanger = defaultEffectParams(ChainEffect::flanger);
  EXPECT_EQ(flanger.fxRate, 0.25f);
  EXPECT_EQ(flanger.fxDepth, 0.5f);
  EXPECT_EQ(flanger.fxFeedback, 0.25f);
  EXPECT_EQ(defaultEffectMix(ChainEffect::flanger), 0.35f);
}

TEST(ChainEffectTest, EditsRejectUnknownControlsAndClampOnlyFiniteValues) {
  EffectParams p;
  constexpr auto delay = ChainEffect::delay;
  constexpr auto flanger = ChainEffect::flanger;
  EXPECT_FALSE(setEffectParam(p, ChainEffect::none, "fxFeedback", 0.1));
  EXPECT_FALSE(setEffectParam(p, flanger, "fxTime", 0.1));
  EXPECT_FALSE(setEffectParam(p, delay, "fxRate", 0.1));
  EXPECT_FALSE(setEffectParam(p, delay, "fxDepth", 0.1));
  EXPECT_FALSE(setEffectParam(p, delay, "mix", 0.1));
  EXPECT_FALSE(setEffectParam(p, delay, "fxTime", std::numeric_limits<double>::quiet_NaN()));
  EXPECT_FALSE(setEffectParam(p, delay, "fxFeedback", std::numeric_limits<double>::infinity()));
  EXPECT_EQ(p.fxTime, 375.0f);
  EXPECT_EQ(p.fxFeedback, 0.35f);
  EXPECT_TRUE(setEffectParam(p, delay, "fxTime", std::numeric_limits<double>::max()));
  EXPECT_EQ(p.fxTime, 2000.0f);
  EXPECT_TRUE(setEffectParam(p, delay, "fxTime", 0.0));
  EXPECT_EQ(p.fxTime, 10.0f);
  EXPECT_TRUE(setEffectParam(p, delay, "fxFeedback", -1.0));
  EXPECT_EQ(p.fxFeedback, 0.0f);
  EXPECT_TRUE(setEffectParam(p, flanger, "fxFeedback", -1.0));
  EXPECT_EQ(p.fxFeedback, -0.9f);
  EXPECT_TRUE(setEffectParam(p, flanger, "fxRate", 0.0));
  EXPECT_EQ(p.fxRate, 0.05f);
  EXPECT_TRUE(setEffectParam(p, flanger, "fxDepth", 1.1));
  EXPECT_EQ(p.fxDepth, 1.0f);
}

TEST(TimeEffectsTest, DottedEighthAt120BpmRepeatsOnGridWithoutStereoBleed) {
  // 375 ms at 44.1 kHz falls halfway between samples. Round to the
  // nearest sample once and preserve that interval on every repeat.
  for (double hz : {1234.5678, 44100.0, 48000.0, 96000.0, 192000.0, 384000.0, 768000.0}) {
    SCOPED_TRACE(hz);
    TimeEffects fx;
    fx.prepare(ChainEffect::delay, hz);
    EffectParams p;
    p.fxTime = 375.0f;
    p.fxFeedback = 0.5f;
    const int beat = static_cast<int>(std::round(0.375 * hz));
    Audio audio(2, 3 * beat + 1);
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    stream(fx, audio, p, 127);
    EXPECT_EQ(audio.getMagnitude(1, 0, audio.getNumSamples()), 0.0f);
    for (int repeat = 1; repeat <= 3; ++repeat) {
      EXPECT_EQ(audio.getMagnitude(0, (repeat - 1) * beat + 1, beat - 1), 0.0f);
      EXPECT_EQ(audio.getSample(0, repeat * beat), 1.0f / (1 << (repeat - 1)));
    }
    EXPECT_EQ(audio.getSample(0, 0), 0.0f);
  }
}

TEST(TimeEffectsTest, OnlyPreNeedsBothSidesOfAPitchOrInPhaseTremoloGlide) {
  for (auto kind : {ChainEffect::whammy, ChainEffect::harmonizer, ChainEffect::octaver, ChainEffect::tremolo}) {
    SCOPED_TRACE(effectTitle(kind));
    TimeEffects fx;
    fx.prepare(kind, 48000);
    auto active = defaultEffectParams(kind);
    active.fxPedal = 1;
    auto dry = active;
    dry.fxPedal = dry.fxSemitones = dry.fxOctave = dry.fxDepth = 0;
    Audio block(2, 128);
    block.clear();
    fx.process(block, active);
    ASSERT_TRUE(fx.needsStereoFeed(true));
    EXPECT_FALSE(fx.needsStereoFeed(false));
    fx.process(block, dry);
    EXPECT_TRUE(fx.needsStereoFeed(true)) << "the old return is still fading";
    for (int i = 0; i < 24; ++i) fx.process(block, dry);
    EXPECT_FALSE(fx.needsStereoFeed(true));
    block.setSample(0, 0, 0.25f);
    fx.process(block, dry);
    EXPECT_EQ(block.getSample(0, 0), 0.25f);
    if (kind == ChainEffect::tremolo) {
      active.fxStereo = 180;
      fx.process(block, active);
      EXPECT_TRUE(fx.needsStereoFeed(false));
    }
  }
}

TEST(TimeEffectsTest, MaximumDelaySurvivesRingWrapAndResetDropsTheTail) {
  TimeEffects fx;
  fx.prepare(ChainEffect::delay, 48000);
  EffectParams p;
  p.fxTime = 2000.0f;
  p.fxFeedback = 0.75f;
  Audio audio(1, 96000);
  audio.clear();
  audio.setSample(0, 19, 1.0f);
  fx.process(audio, p);
  EXPECT_EQ(audio.getMagnitude(0, 96000), 0.0f);
  stream(fx, audio, p, 512);
  EXPECT_EQ(audio.getSample(0, 19), 1.0f);
  fx.reset();
  audio.clear();
  stream(fx, audio, p, 17);
  EXPECT_EQ(audio.getMagnitude(0, 96000), 0.0f);
}

TEST(TimeEffectsTest, TwoDelayBlocksHaveIndependentTapsAndHistories) {
  TimeEffects first, second;
  first.prepare(ChainEffect::delay, 48000);
  second.prepare(ChainEffect::delay, 48000);
  EffectParams a, b;
  a.fxTime = 10.0f;
  b.fxTime = 20.0f;
  a.fxFeedback = b.fxFeedback = 0.0f;
  Audio audio(1, 1600);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  stream(first, audio, a, 1);
  EXPECT_EQ(audio.getSample(0, 480), 1.0f);
  stream(second, audio, b, 31);
  EXPECT_EQ(audio.getMagnitude(0, 1440), 0.0f);
  EXPECT_EQ(audio.getSample(0, 1440), 1.0f);
  EXPECT_EQ(audio.getMagnitude(1441, 159), 0.0f);
}

TEST(TimeEffectsTest, FlangerSweepTracksTheRateAndStaysInPhaseAcrossChannels) {
  TimeEffects fx;
  fx.prepare(ChainEffect::flanger, 48000);
  EffectParams p;
  p.fxRate = 1.0f;
  p.fxDepth = 1.0f;
  p.fxFeedback = 0.0f;
  Audio audio(2, 30000);
  for (int i = 0; i < audio.getNumSamples(); ++i) {
    const auto x = static_cast<float>(std::cos(juce::MathConstants<double>::twoPi * i / 96.0));
    audio.setSample(0, i, x);
    audio.setSample(1, i, x);
  }
  stream(fx, audio, p, 37);
  // At 500 Hz the 3 ms tap is opposite the dry peak. A quarter-cycle
  // later, the 0.5 ms tap is in quadrature. Only the wet tap comes out.
  EXPECT_NEAR(audio.getSample(0, 12000), -1.0f, 1.0e-5f);
  EXPECT_NEAR(audio.getSample(0, 24000), 0.0f, 1.0e-5f);
  for (int i = 0; i < audio.getNumSamples(); ++i)
    ASSERT_EQ(audio.getSample(0, i), audio.getSample(1, i));
}

TEST(TimeEffectsTest, NegativeFeedbackAlternatesAndReprepareDropsOldSamples) {
  TimeEffects fx;
  fx.prepare(ChainEffect::flanger, 48000);
  EffectParams p;
  p.fxDepth = 0.0f;
  p.fxFeedback = -0.5f;
  Audio audio(1, 1200);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  audio.setSample(0, 1199, 1.0f);
  fx.process(audio, p);
  EXPECT_EQ(audio.getSample(0, 144), 1.0f);
  EXPECT_EQ(audio.getSample(0, 288), -0.5f);
  EXPECT_EQ(audio.getSample(0, 432), 0.25f);
  fx.prepare(ChainEffect::flanger, 48000);
  audio.clear();
  fx.process(audio, p);
  EXPECT_EQ(audio.getMagnitude(0, 1200), 0.0f);
}

TEST(TimeEffectsTest, RapidDelayMovesCrossfadeAndSettleAtTheLastTap) {
  TimeEffects fx;
  fx.prepare(ChainEffect::delay, 48000);
  EffectParams p;
  p.fxFeedback = 0.0f;
  Audio audio(1, 256);
  int frame = 0;
  float previous = 0.0f;
  // 10 ms and 15 ms are opposite polarities at 100 Hz. A hard jump
  // between the taps can step by 2. A 25 ms crossfade adds at most 2/1200
  // per sample to the sine's own maximum step of 2 pi / 480.
  for (int block = 0; block < 32; ++block) {
    p.fxTime = block < 8 ? 10.0f : block < 16 ? 15.0f - (block % 5) : 15.0f;
    for (int i = 0; i < 256; ++i)
      audio.setSample(0, i, static_cast<float>(std::cos(juce::MathConstants<double>::twoPi *
                                                       (frame + i) / 480.0)));
    fx.process(audio, p);
    for (int i = 0; i < 256; ++i, ++frame) {
      const float y = audio.getSample(0, i);
      if (frame > 480)
        ASSERT_LT(std::abs(y - previous), 0.016f);
      if (block == 31)
        ASSERT_NEAR(y, -std::cos(juce::MathConstants<double>::twoPi * frame / 480.0), 1.0e-5);
      previous = y;
    }
  }
}

TEST(TimeEffectsTest, InvalidControlsDoNotPoisonFeedbackOrIndexOutsideTheHistory) {
  TimeEffects fx;
  EffectParams p;
  p.fxDepth = p.fxTime = std::numeric_limits<float>::quiet_NaN();
  p.fxRate = std::numeric_limits<float>::infinity();
  p.fxFeedback = 10.0f;
  for (auto kind : {ChainEffect::delay, ChainEffect::flanger}) {
    Audio audio(2, 8192);
    audio.clear();
    audio.setSample(1, 0, 1.0f);
    fx.prepare(kind, 1234.5678);
    stream(fx, audio, p, 73);
    EXPECT_EQ(audio.getMagnitude(0, 0, 8192), 0.0f);
    for (int i = 0; i < 8192; ++i)
      ASSERT_TRUE(std::isfinite(audio.getSample(1, i)));
  }
}

}  // namespace
