#include "PitchEffects.h"
#include "test_helpers.h"

#include <gtest/gtest.h>
#include <cmath>
#include <limits>

namespace {

using Audio = juce::AudioBuffer<float>;

Audio tone(double note, int frames, double rate = kFs, int channels = 1) {
  Audio audio(channels, frames);
  audio.clear();
  const auto x = makeSine(frames, note, 0.5f, rate);
  audio.copyFrom(0, 0, x.data(), frames);
  return audio;
}

void stream(PitchEffects& fx, Audio& audio, const EffectParams& p, int start, int count,
            int blockSize = 127) {
  for (int i = 0; i < count; i += blockSize) {
    Audio block(audio.getArrayOfWritePointers(), audio.getNumChannels(), start + i,
                juce::jmin(blockSize, count - i));
    fx.process(block, p);
  }
}

double amplitude(const Audio& audio, double hz, double rate = kFs) {
  // Skip the attack, then measure at the exact requested frequency.
  const int skip = juce::roundToInt(0.15 * rate);
  return std::sqrt(goertzelPower(audio.getReadPointer(0, skip),
                                 static_cast<size_t>(audio.getNumSamples() - skip), hz, rate));
}

TEST(PitchEffectsTest, OctaverKeepsLowEInTuneAndAddsUpperVoiceAtItsOwnGain) {
  for (double rate : {48000.0, 96000.0, 768000.0}) {
    SCOPED_TRACE(rate);
    PitchEffects fx;
    fx.prepare(ChainEffect::octaver, rate);
    auto p = defaultEffectParams(ChainEffect::octaver);
    p.fxUpper = 0.35f;
    constexpr double e2 = 82.40689;
    auto audio = tone(e2, juce::roundToInt(rate * 0.5), rate);
    stream(fx, audio, p, 0, audio.getNumSamples());
    EXPECT_NEAR(amplitude(audio, e2 * 0.5, rate), 0.5, 0.015);
    EXPECT_NEAR(amplitude(audio, e2 * 2.0, rate), 0.175, 0.015);
    EXPECT_LT(amplitude(audio, e2, rate), 0.005);
  }
}

TEST(PitchEffectsTest, HarmonizerCrossfadesTwoIntervalsAndTunesBothInCents) {
  constexpr double note = 329.62756;
  PitchEffects fx;
  fx.prepare(ChainEffect::harmonizer, kFs);
  auto p = defaultEffectParams(ChainEffect::harmonizer);
  p.fxFine = 31.0f;
  p.fxBlend = 0.3f;
  auto audio = tone(note, 36000, kFs, 2);
  audio.copyFrom(1, 0, audio, 0, 0, audio.getNumSamples());
  audio.applyGain(1, 0, audio.getNumSamples(), -1.0f);
  stream(fx, audio, p, 0, audio.getNumSamples(), 61);
  EXPECT_NEAR(amplitude(audio, note * std::exp2(7.31 / 12.0)), 0.35, 0.01);
  EXPECT_NEAR(amplitude(audio, note * std::exp2(-4.69 / 12.0)), 0.15, 0.01);
  EXPECT_LT(amplitude(audio, note), 0.005);
  for (int i = 0; i < audio.getNumSamples(); ++i)
    ASSERT_EQ(audio.getSample(0, i), -audio.getSample(1, i));
}

TEST(PitchEffectsTest, AChordRetainsAllThreeNotes) {
  // Equal-tempered G major. A monophonic tracker cannot transpose the triad.
  constexpr double notes[] = {195.998, 246.942, 293.665};
  Audio audio(1, 28800);
  audio.clear();
  for (double note : notes) {
    const auto x = makeSine(audio.getNumSamples(), note, 0.2f);
    audio.addFrom(0, 0, x.data(), audio.getNumSamples());
  }
  PitchEffects fx;
  fx.prepare(ChainEffect::harmonizer, kFs);
  auto p = defaultEffectParams(ChainEffect::harmonizer);
  p.fxSemitones = 5;
  fx.process(audio, p);
  for (double note : notes) {
    EXPECT_GT(amplitude(audio, note * std::exp2(5.0 / 12.0)), 0.12) << note;
    EXPECT_LT(amplitude(audio, note), 0.02) << note;
  }
}

TEST(PitchEffectsTest, PedalGlidesThroughTheMusicalMidpointAndReturnsToExactUnison) {
  PitchEffects fx;
  fx.prepare(ChainEffect::whammy, kFs);
  auto p = defaultEffectParams(ChainEffect::whammy);
  p.fxFrom = -12;
  p.fxTo = 12;
  p.fxPedal = 0.5f;
  p.fxGlide = 200;
  auto audio = tone(440.0, 33600);
  const auto original = makeSine(audio.getNumSamples(), 440.0, 0.5f);
  stream(fx, audio, p, 0, 4800);
  for (int i = 0; i < 4800; ++i)
    ASSERT_EQ(audio.getSample(0, i), original[static_cast<size_t>(i)]);

  p.fxPedal = 0.75f;  // +6 st, passing +3 st after 100 ms
  stream(fx, audio, p, 4800, 24000, 23);
  const double mid = goertzelPower(audio.getReadPointer(0, 8640), 1920, 523.25113);
  const double end = goertzelPower(audio.getReadPointer(0, 16800), 12000, 622.25397);
  EXPECT_GT(mid, 0.18);
  EXPECT_GT(end, 0.23);

  p.fxPedal = 0.5f;
  p.fxGlide = 5;
  stream(fx, audio, p, 28800, 4800);
  for (int i = 30000; i < audio.getNumSamples(); ++i)
    ASSERT_EQ(audio.getSample(0, i), original[static_cast<size_t>(i)]);
}

TEST(PitchEffectsTest, FastReversalsAndWindowChangesDoNotStepOrDependOnBlockSize) {
  auto render = [](int blockSize) {
    PitchEffects fx;
    fx.prepare(ChainEffect::whammy, kFs);
    auto p = defaultEffectParams(ChainEffect::whammy);
    p.fxFrom = -24;
    p.fxTo = 24;
    p.fxGlide = 5;
    auto audio = tone(110.0, 96 * 317);
    for (int n = 0; n < 96; ++n) {
      p.fxPedal = n % 6 < 3 ? 0.0f : 1.0f;
      p.fxWindow = n % 19 < 10 ? 20.0f : 100.0f;
      stream(fx, audio, p, n * 317, 317, blockSize);
    }
    return audio;
  };
  const auto large = render(317);
  const auto small = render(1);
  EXPECT_GT(large.getMagnitude(0, large.getNumSamples()), 0.45f);
  for (int i = 1; i < large.getNumSamples(); ++i) {
    ASSERT_EQ(large.getSample(0, i), small.getSample(0, i)) << i;
    ASSERT_LT(std::abs(large.getSample(0, i) - large.getSample(0, i - 1)), 0.08f) << i;
  }
}

TEST(PitchEffectsTest, ExtremeShiftsStayInTuneAndLimitFoldback) {
  PitchEffects fx;
  auto p = defaultEffectParams(ChainEffect::octaver);
  p.fxWindow = 20;
  for (float octave : {-2.0f, 2.0f}) {
    fx.prepare(ChainEffect::octaver, kFs);
    p.fxOctave = octave;
    p.fxFine = 50 * octave;
    auto audio = tone(440.0, 24000);
    fx.process(audio, p);
    EXPECT_NEAR(amplitude(audio, 440.0 * std::exp2(octave * 12.5 / 12.0)), 0.5, 0.015);
  }
  // Two octaves up, the 10 kHz partial would alias to 8 kHz.
  fx.reset();
  p.fxFine = 0;
  auto high = tone(10000.0, 24000);
  fx.process(high, p);
  EXPECT_LT(high.getRMSLevel(0, 7200, 16800), 0.01f);
}

TEST(PitchEffectsTest, AnUpperPartialCannotHideBetweenCorrelationSamples) {
  // Sampling the waveform uniformly every 0.25 ms can miss this sine.
  PitchEffects fx;
  fx.prepare(ChainEffect::octaver, kFs);
  auto p = defaultEffectParams(ChainEffect::octaver);
  p.fxOctave = 1;
  auto audio = tone(2000.0, 24000);
  fx.process(audio, p);
  EXPECT_NEAR(amplitude(audio, 4000.0), 0.5, 0.015);
}

TEST(PitchEffectsTest, SilentChannelsStaySilentAndResetInvalidatesBothTaps) {
  for (auto kind : {ChainEffect::octaver, ChainEffect::harmonizer, ChainEffect::whammy}) {
    SCOPED_TRACE(static_cast<int>(kind));
    PitchEffects fx;
    fx.prepare(kind, kFs);
    auto p = defaultEffectParams(kind);
    p.fxBlend = p.fxUpper = 0.5f;
    p.fxPedal = 1;
    p.fxWindow = 100;
    auto audio = tone(196.0, 13579, kFs, 2);
    stream(fx, audio, p, 0, audio.getNumSamples(), 37);
    EXPECT_GT(audio.getMagnitude(0, 0, audio.getNumSamples()), 0.2f);
    EXPECT_EQ(audio.getMagnitude(1, 0, audio.getNumSamples()), 0.0f);
    fx.reset();
    audio.clear();
    fx.process(audio, p);
    EXPECT_EQ(audio.getMagnitude(0, audio.getNumSamples()), 0.0f);

    p.fxPedal = p.fxWindow = p.fxFine = std::numeric_limits<float>::quiet_NaN();
    p.fxSecond = std::numeric_limits<float>::infinity();
    audio.setSample(1, 0, std::numeric_limits<float>::infinity());
    fx.process(audio, p);
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < audio.getNumSamples(); ++i)
        ASSERT_EQ(audio.getSample(ch, i), 0.0f);
  }
}

}  // namespace
