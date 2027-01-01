#include "GateLearn.h"
#include "chain_test_helpers.h"

#include <algorithm>
#include <limits>

namespace {

using State = GateLearn::State;
constexpr int kWindow = 4800;
constexpr int kFrames = kWindow * 30;

GateLearn::Result measure(const std::vector<float>& audio, float gain = 1.0f) {
  GateLearn meter;
  const auto id = meter.start();
  meter.process(audio.data(), nullptr, static_cast<int>(audio.size()), kFs, gain);
  return meter.poll(id);
}

TEST(GateLearnTest, ThreeSecondsOfAudioIndependentOfHostBlockSize) {
  for (const int rate : {44100, 48000, 96000, 192000}) {
    const auto audio = makeSine(3 * rate, 1000, 0.0001f, rate);
    for (const int block : {31, 512, 6507}) {
      GateLearn meter;
      const auto id = meter.start();
      const int last = 3 * rate - 1;
      for (int i = 0; i < last; i += block)
        meter.process(audio.data() + i, nullptr, std::min(block, last - i), rate, 1);
      EXPECT_EQ(meter.poll(id).state, State::listening);
      EXPECT_EQ(meter.poll(id).windows, 29);
      meter.process(&audio.back(), nullptr, 1, rate, 1);
      const auto result = meter.poll(id);
      ASSERT_EQ(result.state, State::ready);
      EXPECT_EQ(result.floorDb, -83);
      EXPECT_EQ(result.thresholdDb, -74);
    }
  }
}

TEST(GateLearnTest, UsesLouderChannelAndInputGainEvenWithASilentJack) {
  const std::vector<float> silence(kFrames);
  const auto quiet = makeSine(kFrames, 500, 0.0001f);
  const auto loud = makeSine(kFrames, 500, 0.001f);
  for (const auto* other : {&quiet, &silence}) {
    for (bool swap : {false, true}) {
      GateLearn meter;
      const auto id = meter.start();
      const auto* l = swap ? loud.data() : other->data();
      const auto* r = swap ? other->data() : loud.data();
      meter.process(l, r, kFrames, kFs, 2);
      const auto result = meter.poll(id);
      EXPECT_EQ(result.state, State::ready);
      EXPECT_EQ(result.floorDb, -57);
      EXPECT_EQ(result.thresholdDb, -48);
    }
  }
}

TEST(GateLearnTest, UpperPercentileTracksRepeatedNoiseButIgnoresIsolatedChanges) {
  auto noise = makeNoise(kFrames, 1517, 0.001f);
  const auto initial = measure(noise);
  ASSERT_EQ(initial.state, State::ready);
  EXPECT_EQ(initial.floorDb, -65);
  for (int i = 0; i < 3 * kWindow; ++i) noise[i] *= 1.75f;
  EXPECT_EQ(measure(noise).floorDb, -65);
  for (int i = 3 * kWindow; i < 4 * kWindow; ++i) noise[i] *= 1.75f;
  EXPECT_EQ(measure(noise).floorDb, -60);
}

TEST(GateLearnTest, IgnoresDcOffsetForBothFloorAndTransientDetection) {
  auto noise = makeNoise(kFrames, 1517, 0.0001f);
  const auto clean = measure(noise);
  ASSERT_EQ(clean.state, State::ready);
  for (auto& sample : noise) sample += 0.001f;
  const auto biased = measure(noise);
  ASSERT_EQ(biased.state, State::ready);
  EXPECT_EQ(biased.floorDb, clean.floorDb);
  EXPECT_EQ(biased.thresholdDb, clean.thresholdDb);

  noise.back() = 0.0f;  // A negative transient relative to the window mean.
  EXPECT_EQ(measure(noise).state, State::unstable);
}

TEST(GateLearnTest, RejectsSilenceDcNoiseBelowKnobRangeAndSteadyLoudInput) {
  EXPECT_EQ(measure(std::vector<float>(kFrames)).state, State::noSignal);
  EXPECT_EQ(measure(std::vector<float>(kFrames, 0.001f)).state, State::noSignal);
  EXPECT_EQ(measure(makeSine(kFrames, 1000, 0.000001f)).state, State::noSignal);
  EXPECT_EQ(measure(makeSine(kFrames, 1000, 0.1f)).state, State::tooLoud);
  const auto minimum = measure(makeSine(kFrames, 1000, 0.0000052f));
  EXPECT_EQ(minimum.state, State::ready);
  EXPECT_EQ(minimum.thresholdDb, -100);
}

TEST(GateLearnTest, RejectsDropoutChangingLevelsAndASinglePickTransient) {
  auto audio = makeSine(kFrames, 1000, 0.001f);
  audio.back() = 0.015f;
  EXPECT_EQ(measure(audio).state, State::unstable);
  std::fill_n(audio.begin() + kFrames - kWindow, kWindow, 0.0f);
  EXPECT_EQ(measure(audio).state, State::unstable);
  audio = makeSine(kFrames, 1000, 0.001f);
  for (int i = 0; i < kFrames / 2; ++i) audio[i] *= 2.5f;
  EXPECT_EQ(measure(audio).state, State::unstable);
}

TEST(GateLearnTest, RejectsRawAndPostGainClippingAndInvalidSamples) {
  EXPECT_EQ(measure({1.0f}, 0.5f).state, State::clipped);
  EXPECT_EQ(measure({-0.5f}, 2.0f).state, State::clipped);
  EXPECT_EQ(measure({std::numeric_limits<float>::quiet_NaN()}).state, State::invalid);
  EXPECT_EQ(measure({std::numeric_limits<float>::infinity()}).state, State::invalid);
  EXPECT_EQ(measure({0.0f}, std::numeric_limits<float>::quiet_NaN()).state, State::invalid);
  GateLearn meter;
  const auto id = meter.start();
  const float l = 0.0f, r = -1.0f;
  meter.process(&l, &r, 1, kFs, 1);
  EXPECT_EQ(meter.poll(id).state, State::clipped);
}

TEST(GateLearnTest, RejectsChangesToGainRateAndChannelCountDuringCapture) {
  GateLearn meter;
  const float x = 0.0001f;
  for (int change = 0; change < 3; ++change) {
    const auto id = meter.start();
    meter.process(&x, nullptr, 1, kFs, 1);
    meter.process(&x, change == 0 ? &x : nullptr, 1, change == 1 ? 44100 : kFs,
                  change == 2 ? 2 : 1);
    EXPECT_EQ(meter.poll(id).state, State::unstable);
  }
}

TEST(GateLearnTest, RestartAndCancelIsolatePartialWindowsAndCompletedPreviews) {
  GateLearn meter;
  const auto audio = makeSine(kFrames, 1000, 0.001f);
  const auto old = meter.start();
  meter.process(audio.data(), nullptr, kFrames - 1, kFs, 8);
  meter.cancel(old);
  meter.process(audio.data(), nullptr, 1, kFs, 8);
  EXPECT_EQ(meter.poll(old).state, State::idle);
  const auto id = meter.start();
  meter.cancel(old);
  meter.process(audio.data(), nullptr, 1, kFs, 1);
  EXPECT_EQ(meter.poll(id).windows, 0);
  meter.process(audio.data() + 1, nullptr, kFrames - 1, kFs, 1);
  const float clip = 2;
  meter.process(&clip, nullptr, 1, kFs, 1);
  EXPECT_EQ(meter.poll(id).thresholdDb, -54);
  const auto next = meter.start();
  EXPECT_EQ(meter.poll(id).state, State::idle);
  EXPECT_EQ(meter.poll(next).state, State::listening);
  meter.process(&clip, nullptr, 1, kFs, 1);
  EXPECT_EQ(meter.poll(next).state, State::clipped);
  meter.cancel(next);
  EXPECT_EQ(meter.poll(next).state, State::idle);
}

TEST(GateLearnTest, AudioRestartInvalidatesAnUnappliedSuggestionAndPartialCapture) {
  TONE3000Processor proc;
  constexpr int block = 480;
  proc.setPlayConfigDetails(2, 2, kFs, block);
  proc.prepareToPlay(kFs, block);
  auto& meter = proc.gateLearn;
  const auto quiet = makeSine(kFrames, 1000, 0.0002f);
  const auto ready = meter.start();
  meter.process(quiet.data(), nullptr, kFrames, kFs, 1);
  ASSERT_EQ(meter.poll(ready).state, State::ready);

  // Some hosts re-prepare directly without releasing the old device first.
  proc.prepareToPlay(2 * kFs, block);
  EXPECT_EQ(meter.poll(ready).state, State::idle);
  const auto partial = meter.start();
  meter.process(quiet.data(), nullptr, kFrames, 2 * kFs, 1);
  ASSERT_EQ(meter.poll(partial).state, State::listening);
  proc.releaseResources();
  EXPECT_EQ(meter.poll(partial).state, State::idle);
}

TEST(GateLearnTest, RealProcessorTapsSelectedSourceBeforeGateAndLeavesAudioUntouched) {
  const auto left = makeSine(kFrames, 1000, 0.08f);
  const auto right = makeSine(kFrames, 1000, 0.0001f);
  const auto render = [&](bool learn) {
    TONE3000Processor proc;
    constexpr int block = 480;
    proc.setPlayConfigDetails(2, 2, kFs, block);
    proc.setInputMode(TONE3000Processor::InputMode::Right);
    auto* threshold = proc.parameters.getParameter("gateThreshold");
    threshold->setValueNotifyingHost(0.7f);  // -30 dB keeps the gate closed
    proc.parameters.getParameter("inputLevel")->setValueNotifyingHost(0.625f);  // +6 dB
    proc.prepareToPlay(kFs, block);
    const auto id = learn ? proc.gateLearn.start() : 0;
    auto out = processStereoLR(proc, left, right, block);
    if (learn) {
      const auto result = proc.gateLearn.poll(id);
      EXPECT_EQ(result.state, State::ready);
      EXPECT_EQ(result.floorDb, -77);
      EXPECT_EQ(result.thresholdDb, -68);
    }
    EXPECT_NEAR(threshold->getValue(), 0.7f, 0.0001f);
    return out;
  };
  const auto normal = render(false);
  const auto listening = render(true);
  EXPECT_EQ(normal, listening);
}

}  // namespace
