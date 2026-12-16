#include "TapEffects.h"

#include <gtest/gtest.h>
#include <cmath>
#include <limits>

namespace {

using Audio = juce::AudioBuffer<float>;

void stream(TapEffects& fx, Audio& audio, const EffectParams& p, int blockSize = 127,
            bool dualMono = false) {
  for (int i = 0; i < audio.getNumSamples(); i += blockSize) {
    Audio block(audio.getArrayOfWritePointers(), audio.getNumChannels(), i,
                juce::jmin(blockSize, audio.getNumSamples() - i));
    fx.process(block, p, dualMono);
  }
}

TEST(TapEffectsTest, StaticVoicesTrackTheirCentreAndFeedbackAtChainRates) {
  for (auto kind : {ChainEffect::flanger, ChainEffect::chorus}) {
    for (int rate : {48000, 96000, 768000}) {
      SCOPED_TRACE(rate);
      auto p = defaultEffectParams(kind);
      p.fxCentre = kind == ChainEffect::chorus ? 30.0f : 10.0f;
      p.fxFeedback = -0.5f;
      p.fxDepth = 0.0f;
      const int lag = rate / 1000 * static_cast<int>(p.fxCentre);
      Audio audio(1, 2 * lag + 1);
      audio.clear();
      audio.setSample(0, 0, 1.0f);
      TapEffects fx;
      fx.prepare(kind, rate);
      stream(fx, audio, p);
      EXPECT_EQ(audio.getMagnitude(0, lag), 0.0f);
      EXPECT_EQ(audio.getSample(0, lag), 1.0f);
      EXPECT_EQ(audio.getSample(0, 2 * lag), -0.5f);
    }
  }
}

TEST(TapEffectsTest, OppositePhasesSeparateTheSweepsAndChorusAddsASecondVoice) {
  for (auto kind : {ChainEffect::flanger, ChainEffect::chorus}) {
    auto p = defaultEffectParams(kind);
    p.fxRate = 0.05f;  // Modulation barely moves during the first 20 ms.
    p.fxFeedback = 0.0f;
    p.fxDepth = 1.0f;
    TapEffects fx;
    fx.prepare(kind, 48000);
    Audio audio(2, 1024);
    for (float degrees : {0.0f, 180.0f}) {
      SCOPED_TRACE(degrees);
      p.fxStereo = degrees;
      fx.reset();
      audio.clear();
      audio.setSample(0, 0, 1.0f);
      audio.setSample(1, 0, 1.0f);
      stream(fx, audio, p, 17);
      const bool chorus = kind == ChainEffect::chorus;
      const int late = chorus ? 960 : 264;  // 17 + 3 ms, or 3 + 2.5 ms.
      const int early = chorus ? 672 : 24;
      EXPECT_NEAR(audio.getSample(0, late), chorus ? 0.5f : 1.0f, 0.01f);
      EXPECT_EQ(audio.getSample(0, early), 0.0f);
      if (degrees == 0.0f) {
        for (int i = 0; i < audio.getNumSamples(); ++i)
          ASSERT_EQ(audio.getSample(0, i), audio.getSample(1, i));
      } else {
        EXPECT_EQ(audio.getSample(1, late), 0.0f);
        EXPECT_NEAR(audio.getSample(1, early), chorus ? 0.5f : 1.0f, 0.01f);
      }
      if (chorus) {
        EXPECT_GT(audio.getMagnitude(0, 814, 5), 0.25f);
        EXPECT_GT(audio.getMagnitude(1, 814, 5), 0.25f);
      }
    }
  }
}

TEST(TapEffectsTest, BounceCrossFeedsBothDirectionsAndPreservesMono) {
  for (auto kind : {ChainEffect::delay, ChainEffect::echo}) {
    TapEffects fx;
    fx.prepare(kind, 48000);
    EffectParams p;
    p.fxTime = 10.0f;
    p.fxFeedback = 0.5f;
    for (float cross : {0.25f, 1.0f}) {
      fx.reset();
      p.fxPingPong = cross;
      Audio audio(2, 1500);
      audio.clear();
      audio.setSample(0, 0, 1.0f);
      stream(fx, audio, p);
      EXPECT_EQ(audio.getSample(0, 480), 1.0f);
      EXPECT_EQ(audio.getSample(1, 480), 0.0f);
      EXPECT_EQ(audio.getSample(0, 960), 0.5f * (1.0f - cross));
      EXPECT_EQ(audio.getSample(1, 960), 0.5f * cross);
      EXPECT_EQ(audio.getSample(1, 1440), 0.5f * cross * (1.0f - cross));
      if (cross == 1.0f)
        EXPECT_EQ(audio.getSample(0, 1440), 0.25f);
    }
    Audio mono(1, 961);
    mono.clear();
    mono.setSample(0, 0, 1.0f);
    stream(fx, mono, p);
    EXPECT_EQ(mono.getMagnitude(0, 480), 0.0f);
    EXPECT_EQ(mono.getSample(0, 960), 0.5f);
  }
}

TEST(TapEffectsTest, BounceAlternatesDuplicatedGuitarAndPreservesTheMonoSum) {
  for (auto kind : {ChainEffect::delay, ChainEffect::echo}) {
    TapEffects fx;
    fx.prepare(kind, 48000);
    EffectParams p;
    p.fxTime = 10.0f;
    p.fxFeedback = 0.5f;
    for (float cross : {0.0f, 0.5f, 1.0f}) {
      fx.reset();
      p.fxPingPong = cross;
      Audio audio(2, 1441);
      audio.clear();
      audio.setSample(0, 0, 0.25f);
      audio.setSample(1, 0, 0.25f);
      stream(fx, audio, p, 31);
      EXPECT_EQ(audio.getSample(0, 480), 0.25f * (1.0f + cross));
      EXPECT_EQ(audio.getSample(1, 480), 0.25f * (1.0f - cross));
      EXPECT_EQ(audio.getSample(0, 960) + audio.getSample(1, 960), 0.25f);
      EXPECT_EQ(audio.getSample(0, 1440) + audio.getSample(1, 1440), 0.125f);
      if (cross == 1.0f) {
        EXPECT_EQ(audio.getSample(1, 960), 0.25f);
        EXPECT_EQ(audio.getSample(0, 1440), 0.125f);
      }
    }

    // An input on the right alone must still start on the right.
    fx.reset();
    Audio right(2, 961);
    right.clear();
    right.setSample(1, 0, 0.5f);
    stream(fx, right, p);
    EXPECT_EQ(right.getSample(0, 480), 0.0f);
    EXPECT_EQ(right.getSample(1, 480), 0.5f);
    EXPECT_EQ(right.getSample(0, 960), 0.25f);
  }
}

TEST(TapEffectsTest, PlayingOnTheRightDucksTheLeftReturnWithoutErasingItsTail) {
  for (auto kind : {ChainEffect::delay, ChainEffect::echo}) {
    TapEffects fx;
    fx.prepare(kind, 48000);
    EffectParams p;
    p.fxTime = 500.0f;
    p.fxFeedback = 0.5f;
    p.fxDuck = 1.0f;
    Audio audio(2, 72001);
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    for (int i = 19200; i < 24000; ++i)
      audio.setSample(1, i, 1.0f);
    stream(fx, audio, p);
    EXPECT_LT(audio.getSample(0, 24000), 0.15f);
    EXPECT_GT(audio.getSample(0, 48000), 0.30f);
    EXPECT_NEAR(audio.getSample(0, 72000), 0.25f, 0.01f);
  }
}

TEST(TapEffectsTest, DualMonoMatchesTwoIndependentMonoInstancesAfterStereo) {
  for (auto kind : {ChainEffect::delay, ChainEffect::echo, ChainEffect::flanger,
                    ChainEffect::chorus}) {
    SCOPED_TRACE(effectToString(kind).toStdString());
    auto p = defaultEffectParams(kind);
    p.fxTime = 10.0f;
    p.fxFeedback = 0.5f;
    p.fxPingPong = p.fxDuck = p.fxDepth = 1.0f;
    p.fxStereo = 180.0f;
    Audio audio(2, 4096);
    audio.clear();
    audio.setSample(0, 0, 1.0f);
    // The right input overlaps the left repeats. Stereo would duck them
    // and feed them across, or offset the right sweep by half a cycle.
    for (int i = 100; i < 1600; ++i)
      audio.setSample(1, i, 0.8f);

    Audio expected(audio);
    for (int c = 0; c < 2; ++c) {
      auto* channel = expected.getWritePointer(c);
      Audio mono(&channel, 1, expected.getNumSamples());
      TapEffects reference;
      reference.prepare(kind, 48000);
      stream(reference, mono, p);
      ASSERT_GT(mono.getMagnitude(0, mono.getNumSamples()), 0.01f);
    }

    TapEffects pair;
    pair.prepare(kind, 48000);
    Audio previous(audio);
    stream(pair, previous, p);
    stream(pair, audio, p, 61, true);
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < audio.getNumSamples(); ++i)
        ASSERT_FLOAT_EQ(audio.getSample(c, i), expected.getSample(c, i));
  }
}

float toneRms(ChainEffect kind, int hz, float lowCut, float highCut) {
  TapEffects fx;
  fx.prepare(kind, 48000);
  EffectParams p;
  p.fxTime = p.fxCentre = 10.0f;
  p.fxFeedback = p.fxDepth = 0.0f;
  p.fxLowCut = lowCut;
  p.fxHighCut = highCut;
  Audio audio(1, 9600);
  for (int i = 0; i < 9600; ++i)
    audio.setSample(0, i, static_cast<float>(
        std::sin(juce::MathConstants<double>::twoPi * hz * i / 48000.0)));
  stream(fx, audio, p);
  return audio.getRMSLevel(0, 4800, 4800);
}

TEST(TapEffectsTest, CutsAttenuateTheSelectedEndOfTheWetSpectrum) {
  for (auto kind : {ChainEffect::delay, ChainEffect::echo, ChainEffect::flanger,
                    ChainEffect::chorus}) {
    SCOPED_TRACE(effectToString(kind).toStdString());
    EXPECT_NEAR(toneRms(kind, 100, 0, 20000), 0.7071f, 0.001f);
    EXPECT_NEAR(toneRms(kind, 8000, 0, 20000), 0.7071f, 0.001f);
    EXPECT_LT(toneRms(kind, 100, 1000, 20000), 0.10f);
    EXPECT_GT(toneRms(kind, 8000, 1000, 20000), 0.68f);
    EXPECT_LT(toneRms(kind, 8000, 0, 1000), 0.10f);
    EXPECT_GT(toneRms(kind, 100, 0, 1000), 0.68f);
  }
}

TEST(TapEffectsTest, TapeDriveRoundsPeaksWhileKeepingQuietNotes) {
  TapEffects fx;
  fx.prepare(ChainEffect::echo, 48000);
  EffectParams p;
  p.fxTime = 10.0f;
  p.fxDrive = 0.7f;
  p.fxFeedback = 0.0f;
  Audio audio(1, 500);
  audio.clear();
  audio.setSample(0, 0, 0.02f);
  audio.setSample(0, 1, 1.0f);
  audio.setSample(0, 2, -1.0f);
  stream(fx, audio, p);
  EXPECT_NEAR(audio.getSample(0, 480), 0.02f, 0.0001f);
  EXPECT_GT(audio.getSample(0, 481), 0.4f);
  EXPECT_LT(audio.getSample(0, 481), 0.6f);
  EXPECT_EQ(audio.getSample(0, 482), -audio.getSample(0, 481));
}

TEST(TapEffectsTest, TapeDriftMovesBothWaysAndStaysInsideItsSpan) {
  TapEffects fx;
  fx.prepare(ChainEffect::echo, 48000);
  EffectParams p;
  p.fxTime = 10.0f;
  p.fxFlutter = 1.0f;
  p.fxFeedback = 0.0f;
  Audio audio(1, 49000);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  audio.setSample(0, 48000, 1.0f);
  stream(fx, audio, p);
  // The first impulse arrives late and the next one arrives early.
  EXPECT_GT(audio.getMagnitude(500, 20), 0.45f);
  EXPECT_GT(audio.getMagnitude(48440, 20), 0.45f);
  EXPECT_EQ(audio.getMagnitude(0, 440), 0.0f);
  EXPECT_EQ(audio.getMagnitude(520, 47920), 0.0f);
  EXPECT_EQ(audio.getMagnitude(48520, 480), 0.0f);
}

TEST(TapEffectsTest, FilterAutomationFadesInAndBackToExactBypass) {
  TapEffects fx;
  fx.prepare(ChainEffect::delay, 48000);
  EffectParams p;
  p.fxTime = 10.0f;
  p.fxFeedback = 0.0f;
  Audio audio(1, 1500);
  for (int block = 0; block < 3; ++block) {
    p.fxLowCut = block == 1 ? 1000.0f : 0.0f;
    for (int i = 0; i < 1500; ++i)
      audio.setSample(0, i, 1.0f);
    stream(fx, audio, p);
    if (block == 0)
      continue;
    EXPECT_NEAR(audio.getSample(0, 0), block == 1 ? 1.0f : 0.0f, 0.002f);
    for (int i = 1; i < 1500; ++i)
      ASSERT_LT(std::abs(audio.getSample(0, i) - audio.getSample(0, i - 1)), 0.003f);
    if (block == 1)
      EXPECT_NEAR(audio.getSample(0, 1499), 0.0f, 1.0e-6f);
    else
      EXPECT_EQ(audio.getSample(0, 1499), 1.0f);
  }
}

TEST(TapEffectsTest, MaximumEchoHasRoomForPositiveFlutterAtTheHighestChainRate) {
  constexpr int rate = 768000;
  constexpr int lag = 2 * rate;
  TapEffects fx;
  fx.prepare(ChainEffect::echo, rate);
  EffectParams p;
  p.fxTime = 2000.0f;
  p.fxFlutter = 1.0f;
  p.fxFeedback = 0.0f;
  Audio audio(1, lag + 1024);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  stream(fx, audio, p, 512);
  EXPECT_EQ(audio.getMagnitude(0, lag), 0.0f);
  EXPECT_GT(audio.getMagnitude(lag, 618), 0.45f);
  EXPECT_EQ(audio.getMagnitude(lag + 618, 406), 0.0f);
}

TEST(TapEffectsTest, MalformedControlsAndNonfiniteInputDoNotEnterTheFeedbackLoop) {
  for (auto kind : {ChainEffect::echo, ChainEffect::chorus}) {
    TapEffects fx;
    fx.prepare(kind, 1234.5678);
    auto p = defaultEffectParams(kind);
    p.fxCentre = p.fxStereo = p.fxFlutter = p.fxDuck = std::numeric_limits<float>::quiet_NaN();
    p.fxLowCut = p.fxHighCut = p.fxDrive = p.fxPingPong = std::numeric_limits<float>::infinity();
    p.fxFeedback = 10.0f;
    p.fxTime = 10.0f;
    Audio audio(1, 2000);
    audio.clear();
    audio.setSample(0, 0, std::numeric_limits<float>::quiet_NaN());
    audio.setSample(0, 1, std::numeric_limits<float>::infinity());
    audio.setSample(0, 2, 1.0f);
    stream(fx, audio, p, 31);
    for (int i = 0; i < audio.getNumSamples(); ++i)
      ASSERT_TRUE(std::isfinite(audio.getSample(0, i)));
    EXPECT_GT(audio.getMagnitude(0, 100), 0.1f);
    EXPECT_LT(audio.getMagnitude(1900, 100), 0.001f);
  }
}

TEST(TapEffectsTest, ResetRestartsModulationFiltersAndEnvelopeRegardlessOfBlockSize) {
  for (auto kind : {ChainEffect::echo, ChainEffect::chorus}) {
    TapEffects fx;
    fx.prepare(kind, 44100);
    auto p = defaultEffectParams(kind);
    p.fxTime = 20.0f;
    p.fxLowCut = 90.0f;
    p.fxHighCut = 5200.0f;
    p.fxDuck = 0.8f;
    p.fxStereo = 90.0f;
    Audio first(2, 4096);
    first.clear();
    for (int i = 0; i < 4096; i += 177) {
      first.setSample(0, i, 1.0f);
      first.setSample(1, i, -0.5f);
    }
    Audio second(first);
    fx.process(first, p);
    ASSERT_GT(first.getMagnitude(0, 4096), 0.01f);
    fx.reset();
    stream(fx, second, p, 37);
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < 4096; ++i)
        ASSERT_EQ(first.getSample(c, i), second.getSample(c, i));
  }
}

}  // namespace
