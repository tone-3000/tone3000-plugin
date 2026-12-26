#include "ModulationEffects.h"

#include <gtest/gtest.h>
#include <cmath>
#include <limits>

namespace {

using Audio = juce::AudioBuffer<float>;
constexpr ChainEffect effects[]{ChainEffect::phaser, ChainEffect::tremolo,
                                ChainEffect::rotary, ChainEffect::envelope};

void tone(Audio& audio, double hz, float level = 1.0f) {
  for (int i = 0; i < audio.getNumSamples(); ++i) {
    const auto sample = level * static_cast<float>(
        std::cos(juce::MathConstants<double>::twoPi * hz * i / 48000.0));
    for (int c = 0; c < audio.getNumChannels(); ++c)
      audio.setSample(c, i, sample);
  }
}

void stream(ModulationEffects& fx, Audio& audio, const EffectParams& params, int blockSize) {
  for (int i = 0; i < audio.getNumSamples(); i += blockSize) {
    Audio block(audio.getArrayOfWritePointers(), audio.getNumChannels(), i,
                juce::jmin(blockSize, audio.getNumSamples() - i));
    fx.process(block, params);
  }
}

TEST(ModulationEffectsTest, PhaserPairsCancelOrReinforceAtTheCentre) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::phaser, 48000);
  auto p = defaultEffectParams(ChainEffect::phaser);
  p.fxDepth = p.fxFeedback = 0.0f;
  p.fxCentre = 1000.0f;
  Audio audio(1, 960);
  for (int pairs = 1; pairs <= 4; ++pairs) {
    fx.reset();
    p.fxStages = static_cast<float>(2 * pairs);
    tone(audio, 1000);
    fx.process(audio, p);
    // At its corner each stage shifts a sine by 90 degrees. The wet
    // signal alone stays at unity, then a 50/50 mix gives a notch or peak.
    EXPECT_NEAR(audio.getRMSLevel(0, 480, 480), std::sqrt(0.5), 1.0e-5);
    EXPECT_NEAR(0.5 * (1.0 + audio.getSample(0, 480)), pairs % 2 ? 0.0 : 1.0, 1.0e-5);
  }
}

TEST(ModulationEffectsTest, StereoPhaserMovesTheNotchFromOneSideToTheOther) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::phaser, 48000);
  auto p = defaultEffectParams(ChainEffect::phaser);
  p.fxRate = 4;
  p.fxStages = 2;
  p.fxFeedback = 0;
  p.fxDepth = 0.5f;
  p.fxCentre = 500;
  p.fxStereo = 180;
  Audio audio(2, 12001);
  tone(audio, 1000);
  stream(fx, audio, p, 73);
  // The other side is two octaves below the tone. The pair shifts it
  // by about 304 degrees, so the real component there is about 0.56.
  EXPECT_NEAR(audio.getSample(0, 6000), 0.56f, 0.01f);
  EXPECT_NEAR(audio.getSample(1, 6000), -1.0f, 0.001f);
  EXPECT_NEAR(audio.getSample(0, 12000), -1.0f, 0.001f);
  EXPECT_NEAR(audio.getSample(1, 12000), 0.56f, 0.01f);
}

TEST(ModulationEffectsTest, ChangingStageCountDoesNotStepBetweenOppositePolarities) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::phaser, 48000);
  auto p = defaultEffectParams(ChainEffect::phaser);
  p.fxFeedback = p.fxDepth = 0;
  p.fxCentre = 200;
  p.fxStages = 2;
  Audio audio(1, 2400);
  tone(audio, 200);
  fx.process(audio, p);
  float previous = audio.getSample(0, 2399);
  EXPECT_NEAR(previous, -1.0f, 0.001f);
  p.fxStages = 8;
  tone(audio, 200);
  stream(fx, audio, p, 31);
  for (int i = 0; i < audio.getNumSamples(); ++i) {
    const float y = audio.getSample(0, i);
    ASSERT_LT(std::abs(y - previous), 0.033f);
    previous = y;
  }
  EXPECT_NEAR(previous, 1.0f, 0.001f);
}

TEST(ModulationEffectsTest, PhaserFeedbackCanReinforceOrOpposeTheInput) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::phaser, 48000);
  auto p = defaultEffectParams(ChainEffect::phaser);
  p.fxDepth = 0;
  Audio audio(1, 2400);
  // Every allpass is in phase at DC. The two feedback polarities thus
  // reinforce and attenuate respectively, without needing a dry blend.
  const auto settled = [&](float feedback) {
    fx.reset();
    p.fxFeedback = feedback;
    tone(audio, 0, 0.1f);
    fx.process(audio, p);
    return audio.getSample(0, 2399);
  };
  EXPECT_NEAR(settled(0), 0.1f, 0.0001f);
  EXPECT_GT(settled(0.6f), 0.15f);
  EXPECT_LT(settled(-0.6f), 0.06f);
}

TEST(ModulationEffectsTest, TremoloFollowsRateDepthAndShapeWithComplementaryStereoGains) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::tremolo, 48000);
  auto p = defaultEffectParams(ChainEffect::tremolo);
  p.fxRate = 4;
  p.fxDepth = 1;
  p.fxStereo = 180;
  Audio audio(2, 12001);
  for (float shape : {0.0f, 1.0f}) {
    fx.reset();
    p.fxShape = shape;
    tone(audio, 0);
    stream(fx, audio, p, 127);
    EXPECT_NEAR(audio.getSample(0, 1500), shape == 0 ? 0.853553 : 1.0, 1.0e-5);
    EXPECT_NEAR(audio.getSample(0, 3000), 0.5f, 1.0e-5f);
    EXPECT_NEAR(audio.getSample(0, 6000), 0.0f, 1.0e-5f);
    EXPECT_NEAR(audio.getSample(0, 12000), 1.0f, 1.0e-5f);
    for (int i = 0; i < audio.getNumSamples(); ++i)
      ASSERT_NEAR(audio.getSample(0, i) + audio.getSample(1, i), 1.0f, 1.0e-6f);
  }
  p.fxDepth = 0;
  tone(audio, 0);
  fx.process(audio, p);
  EXPECT_EQ(audio.getSample(0, 6000), 1.0f);
}

TEST(ModulationEffectsTest, RotaryCrossoverSeparatesTheBandsAndRecombinesFlat) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::rotary, 48000);
  auto p = defaultEffectParams(ChainEffect::rotary);
  p.fxDepth = 0;
  Audio audio(1, 2400);
  const auto gain = [&](float split, float balance) {
    fx.reset();
    p.fxBalance = balance;
    p.fxCrossover = split;
    tone(audio, 800);
    fx.process(audio, p);
    return audio.getRMSLevel(0, 1200, 1200) * std::sqrt(2.0);
  };
  EXPECT_NEAR(gain(800, 0), 0.5, 0.001);
  EXPECT_NEAR(gain(800, 1), 0.5, 0.001);
  EXPECT_NEAR(gain(800, 0.5f), 1.0, 0.001);
  EXPECT_LT(gain(300, 0), 0.03);
  EXPECT_GT(gain(1500, 0), 0.9);
}

TEST(ModulationEffectsTest, RotaryHornPitchRisesOnApproachAndFallsOnRetreat) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::rotary, 48000);
  auto p = defaultEffectParams(ChainEffect::rotary);
  p.fxRate = 6;
  p.fxBalance = p.fxDepth = 1;
  p.fxStereo = 180;
  Audio audio(2, 16001);
  tone(audio, 4800);
  stream(fx, audio, p, 79);
  // Half a revolution contains 400 cycles of the input. Amplitude changes
  // alone cannot add or remove zero crossings.
  const auto cycles = [&](int c, int start) {
    int total = 0;
    for (int i = start; i < start + 4000; ++i)
      if (audio.getSample(c, i) <= 0.0f && audio.getSample(c, i + 1) > 0.0f)
        ++total;
    return total;
  };
  EXPECT_LT(cycles(0, 8000), 398);
  EXPECT_GT(cycles(1, 8000), 402);
  EXPECT_GT(cycles(0, 12000), 402);
  EXPECT_LT(cycles(1, 12000), 398);
}

TEST(ModulationEffectsTest, BassDrumAcceleratesAccordingToTheRampControl) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::rotary, 48000);
  auto p = defaultEffectParams(ChainEffect::rotary);
  p.fxDepth = 1;
  p.fxBalance = 0;
  const auto levelAfterSpeedChange = [&](float ramp) {
    fx.reset();
    p.fxRamp = ramp;
    p.fxRate = 0.1f;
    Audio lead(1, 2400), audio(1, 10800);
    tone(lead, 0);
    fx.process(lead, p);
    p.fxRate = 4;
    tone(audio, 0);
    stream(fx, audio, p, 47);
    return audio.getSample(0, 10799);
  };
  EXPECT_LT(levelAfterSpeedChange(0.1f), 0.85f);
  EXPECT_GT(levelAfterSpeedChange(5.0f), 1.18f);
}

TEST(ModulationEffectsTest, EnvelopeCanOpenOrCloseWithPlayingLevelAndFollowTheNoteTail) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::envelope, 48000);
  auto p = defaultEffectParams(ChainEffect::envelope);
  p.fxResonance = 0.707f;
  p.fxAttack = 0.5f;
  p.fxSensitivity = 24;
  Audio audio(2, 4800);
  const auto note = [&] {
    fx.reset();
    tone(audio, 1200, 0.2f);
    audio.applyGain(1, 0, 4800, 0.005f);
    fx.process(audio, p);
  };
  note();
  EXPECT_GT(audio.getRMSLevel(0, 240, 240), 0.12f);
  EXPECT_LT(audio.getRMSLevel(1, 240, 240), 0.00006f);
  p.fxAttack = 100;
  note();
  EXPECT_LT(audio.getRMSLevel(0, 240, 240), 0.02f);
  p.fxAttack = 0.5f;
  p.fxSensitivity = -24;
  note();
  EXPECT_LT(audio.getRMSLevel(0, 240, 240), 0.02f);
  p.fxSensitivity = 24;
  const auto tail = [&](float release) {
    p.fxRelease = release;
    note();
    tone(audio, 1200, 0.001f);
    fx.process(audio, p);
    return audio.getRMSLevel(0, 4320, 480);
  };
  EXPECT_LT(tail(10), 0.00006f);
  EXPECT_GT(tail(1200), 0.0006f);
  p.fxCutoff = 2400;
  p.fxRange = -3;
  note();
  EXPECT_LT(audio.getRMSLevel(0, 4320, 480), 0.02f);
  EXPECT_GT(audio.getRMSLevel(1, 4320, 480), 0.0006f);
}

TEST(ModulationEffectsTest, EnvelopeResonanceSetsGainAtTheRestingCutoff) {
  ModulationEffects fx;
  fx.prepare(ChainEffect::envelope, 48000);
  auto p = defaultEffectParams(ChainEffect::envelope);
  p.fxRange = 0;
  p.fxCutoff = 1000;
  Audio audio(1, 4800);
  for (float q : {0.5f, 2.0f, 8.0f}) {
    fx.reset();
    p.fxResonance = q;
    tone(audio, 1000, 0.1f);
    fx.process(audio, p);
    EXPECT_NEAR(audio.getRMSLevel(0, 2400, 2400), q * 0.1 * std::sqrt(0.5), 1.0e-5);
  }
}

TEST(ModulationEffectsTest, BlocksChannelsAndResetsPreserveIndependentHistories) {
  for (auto kind : effects) {
    SCOPED_TRACE(effectTitle(kind));
    const auto p = defaultEffectParams(kind);
    for (double hz : {48000.0, 96000.0, 768000.0}) {
      SCOPED_TRACE(hz);
      ModulationEffects fx;
      fx.prepare(kind, hz);
      Audio whole(2, 4097), split(2, 4097);
      tone(whole, 375, 0.25f);
      whole.clear(1, 0, 4097);
      split.makeCopyOf(whole);
      fx.process(whole, p);
      ASSERT_GT(whole.getMagnitude(0, 0, 4097), 0.001f);
      ASSERT_EQ(whole.getMagnitude(1, 0, 4097), 0.0f);
      fx.reset();
      stream(fx, split, p, hz == 48000.0 ? 1 : 103);
      split.addFrom(0, 0, whole, 0, 0, 4097, -1.0f);
      EXPECT_LT(split.getMagnitude(0, 0, 4097), 1.0e-6f);
      Audio mono(1, 2048);
      mono.clear();
      fx.process(mono, p);
      EXPECT_EQ(mono.getMagnitude(0, 2048), 0.0f);
    }
  }
}

TEST(ModulationEffectsTest, ExtremesAndInvalidValuesStayBounded) {
  for (auto kind : effects) {
    SCOPED_TRACE(effectTitle(kind));
    ModulationEffects fx;
    fx.prepare(kind, 48000);
    Audio audio(2, 2048);
    EffectParams p;
    for (int pass = 0; pass < 6; ++pass) {
      for (const auto& control : effectControls(kind))
        p.*control.member = pass == 2 ? std::numeric_limits<float>::quiet_NaN()
                                      : (pass % 2 ? control.min : control.max);
      tone(audio, 375);
      audio.setSample(0, 1, std::numeric_limits<float>::infinity());
      audio.setSample(1, 2, std::numeric_limits<float>::max());
      fx.process(audio, p);
      for (int c = 0; c < 2; ++c)
        for (int i = 0; i < audio.getNumSamples(); ++i)
          ASSERT_LE(std::abs(audio.getSample(c, i)), 8.0f);
    }
    fx.reset();
    audio.clear();
    fx.process(audio, p);
    EXPECT_EQ(audio.getMagnitude(0, 2048), 0.0f);
  }
}

}  // namespace
