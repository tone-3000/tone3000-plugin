// MergeMixer tests
//
// The mechanical guarantees of the mid-chain merge point (MergeMixer.h),
// tested on the unit alone, with no processor around it:
//
//   - two lanes carrying the same signal merge back to it bit for bit (the
//     anchor for "branch then merge is the mono chain"),
//   - the mono bus follows the mono-rig law, ½(balL·L + balR·R), with
//     balance, solo and polarity acting per lane before the sum, and lands
//     on both channels,
//   - the stereo bus places the lanes with the image stage's balance ×
//     constant-power pan law: untouched at the default hard pans,
//   - a frequency split's bands sum at unity on both channels, whatever the
//     bus, with solo and polarity per band,
//   - gain moves and the bus changing width glide (20 ms) and snapTo lands
//     without a ramp,
//   - Align delays the chosen lane before the mix, at any chain rate.
#include "MergeMixer.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

namespace {

constexpr int kBlock = 512;

// Streams two lane signals through `mixer` at fixed params and returns the
// two bus channels. Input length must be a multiple of kBlock.
std::pair<std::vector<float>, std::vector<float>> runBus(MergeMixer& mixer,
                                                         const std::vector<float>& left,
                                                         const std::vector<float>& right,
                                                         const MergeMixerParams& params) {
  std::vector<float> l(kBlock), r(kBlock);
  std::pair<std::vector<float>, std::vector<float>> out;
  for (size_t off = 0; off < left.size(); off += kBlock) {
    std::copy_n(left.begin() + static_cast<std::ptrdiff_t>(off), kBlock, l.begin());
    std::copy_n(right.begin() + static_cast<std::ptrdiff_t>(off), kBlock, r.begin());
    mixer.process(l.data(), r.data(), kBlock, params);
    out.first.insert(out.first.end(), l.begin(), l.end());
    out.second.insert(out.second.end(), r.begin(), r.end());
  }
  return out;
}

std::pair<std::vector<float>, std::vector<float>> runBus(const std::vector<float>& left,
                                                         const std::vector<float>& right,
                                                         const MergeMixerParams& params) {
  MergeMixer mixer;
  mixer.prepare(kFs, kBlock);
  mixer.snapTo(params);
  return runBus(mixer, left, right, params);
}

// The mono bus: streams two lane signals through `mixer` at fixed params and
// returns the merged signal. Asserts the mixer's contract that both channels
// come back identical. Input length must be a multiple of kBlock.
std::vector<float> runMerge(MergeMixer& mixer, const std::vector<float>& left,
                            const std::vector<float>& right, const MergeMixerParams& params) {
  std::vector<float> l(kBlock), r(kBlock), out;
  out.reserve(left.size());
  for (size_t off = 0; off < left.size(); off += kBlock) {
    std::copy_n(left.begin() + static_cast<std::ptrdiff_t>(off), kBlock, l.begin());
    std::copy_n(right.begin() + static_cast<std::ptrdiff_t>(off), kBlock, r.begin());
    mixer.process(l.data(), r.data(), kBlock, params);
    EXPECT_EQ(l, r) << "merged signal must land on both channels";
    out.insert(out.end(), l.begin(), l.end());
  }
  return out;
}

std::vector<float> runMerge(const std::vector<float>& left, const std::vector<float>& right,
                            const MergeMixerParams& params, double rate = kFs) {
  MergeMixer mixer;
  mixer.prepare(rate, kBlock);
  mixer.snapTo(params);
  return runMerge(mixer, left, right, params);
}

float dbGain(float dB) { return std::pow(10.0f, dB / 20.0f); }

}  // namespace

TEST(MergeMixerTest, IdenticalLanesMergeBitExactly) {
  // ½x + ½x == x exactly in float, from the very first sample.
  const auto in = makeNoise(16 * kBlock, 11, 0.5f);
  EXPECT_EQ(runMerge(in, in, {}), in);
}

TEST(MergeMixerTest, SumsAtHalfGainPerLane) {
  const auto a = makeNoise(16 * kBlock, 21, 0.5f);
  const auto b = makeNoise(16 * kBlock, 22, 0.5f);
  const auto out = runMerge(a, b, {});
  for (size_t i = 0; i < out.size(); ++i)
    ASSERT_NEAR(out[i], 0.5f * a[i] + 0.5f * b[i], 1e-6f) << "sample " << i;
}

TEST(MergeMixerTest, BalanceTrimsTheLanesInOpposition) {
  // Full-right balance: Left -12 dB, Right +12 dB, each on top of the ½.
  const auto a = makeNoise(16 * kBlock, 31, 0.25f);
  const auto b = makeNoise(16 * kBlock, 32, 0.25f);
  const auto out = runMerge(a, b, {.balance = 1.0f});
  const float gL = 0.5f * dbGain(-12.0f), gR = 0.5f * dbGain(12.0f);
  for (size_t i = 0; i < out.size(); ++i)
    ASSERT_NEAR(out[i], gL * a[i] + gR * b[i], 1e-5f) << "sample " << i;
}

TEST(MergeMixerTest, SoloMutesTheOtherLane) {
  const auto a = makeNoise(16 * kBlock, 41, 0.5f);
  const auto b = makeNoise(16 * kBlock, 42, 0.5f);

  const auto left = runMerge(a, b, {.soloLeft = true});
  const auto right = runMerge(a, b, {.soloRight = true});
  const auto both = runMerge(a, b, {.soloLeft = true, .soloRight = true});
  for (size_t i = 0; i < a.size(); ++i) {
    ASSERT_NEAR(left[i], 0.5f * a[i], 1e-6f) << "sample " << i;
    ASSERT_NEAR(right[i], 0.5f * b[i], 1e-6f) << "sample " << i;
    // Both solos on (MIDI can do it) leaves both lanes audible.
    ASSERT_NEAR(both[i], 0.5f * a[i] + 0.5f * b[i], 1e-6f) << "sample " << i;
  }
}

TEST(MergeMixerTest, PolarityFlipNullsIdenticalLanes) {
  const auto in = makeNoise(16 * kBlock, 51, 0.5f);
  for (const auto& params :
       {MergeMixerParams{.invertLeft = true}, MergeMixerParams{.invertRight = true}}) {
    const auto out = runMerge(in, in, params);
    for (size_t i = 0; i < out.size(); ++i)
      ASSERT_EQ(out[i], 0.0f) << "sample " << i;
  }
  // Both flipped: the lanes agree again, the merge is just negated.
  const auto out = runMerge(in, in, {.invertLeft = true, .invertRight = true});
  for (size_t i = 0; i < out.size(); ++i)
    ASSERT_EQ(out[i], -in[i]) << "sample " << i;
}

TEST(MergeMixerTest, GainMovesGlideInsteadOfStepping) {
  // DC on the left lane only, then solo the (silent) right lane mid-stream:
  // the output must ramp from ½ to 0 over the 20 ms smoother, never step.
  const std::vector<float> dc(8 * kBlock, 1.0f), silence(8 * kBlock, 0.0f);
  MergeMixer mixer;
  mixer.prepare(kFs, kBlock);
  mixer.snapTo({});
  auto out = runMerge(mixer, dc, silence, {});
  const auto tail = runMerge(mixer, dc, silence, {.soloRight = true});
  out.insert(out.end(), tail.begin(), tail.end());

  const float rampStep = 0.5f / static_cast<float>(0.02 * kFs);
  float maxStep = 0.0f;
  for (size_t i = 1; i < out.size(); ++i)
    maxStep = std::max(maxStep, std::abs(out[i] - out[i - 1]));
  EXPECT_LE(maxStep, rampStep * 1.01f) << "gain change stepped the waveform";
  EXPECT_EQ(out.front(), 0.5f);
  EXPECT_EQ(out.back(), 0.0f);
}

TEST(MergeMixerTest, SnapToLandsWithoutARamp) {
  const auto a = makeNoise(4 * kBlock, 61, 0.5f);
  const auto b = makeNoise(4 * kBlock, 62, 0.5f);
  MergeMixer mixer;
  mixer.prepare(kFs, kBlock);
  mixer.snapTo({.soloLeft = true});
  const auto out = runMerge(mixer, a, b, {.soloLeft = true});
  for (size_t i = 0; i < out.size(); ++i)
    ASSERT_NEAR(out[i], 0.5f * a[i], 1e-6f) << "sample " << i;
}

TEST(MergeMixerTest, AlignDelaysTheChosenLaneBeforeTheSum) {
  // Signal on one lane only, so the merged output is that lane at ½ and its
  // timing is directly readable. Full-right knob = Right delayed 24 ms,
  // full-left = Left; checked at the base chain rate and an oversampled one
  // (the delay is in ms, so the lag in samples scales with the rate).
  for (const double rate : {48000.0, 192000.0}) {
    const int frames = static_cast<int>(rate * 1.5 / kBlock) * kBlock;
    const auto in = makeNoise(frames, 71, 0.5f);
    const std::vector<float> silence(in.size(), 0.0f);
    const auto lag = static_cast<size_t>(std::lround(24.0e-3 * rate));
    const auto settled = static_cast<size_t>(rate);  // past the 40 ms glide

    const auto right = runMerge(silence, in, {.alignEnabled = true, .alignOffset = 1.0f}, rate);
    const auto left = runMerge(in, silence, {.alignEnabled = true, .alignOffset = 0.0f}, rate);
    // The undelayed lane passes on time.
    const auto onTime = runMerge(in, silence, {.alignEnabled = true, .alignOffset = 1.0f}, rate);
    for (size_t i = settled; i < in.size(); ++i) {
      ASSERT_NEAR(right[i], 0.5f * in[i - lag], 1e-4f) << "rate " << rate << " sample " << i;
      ASSERT_NEAR(left[i], 0.5f * in[i - lag], 1e-4f) << "rate " << rate << " sample " << i;
      ASSERT_EQ(onTime[i], 0.5f * in[i]) << "rate " << rate << " sample " << i;
    }
  }
}

TEST(MergeMixerTest, AlignOffLeavesTheKnobInert) {
  const auto in = makeNoise(16 * kBlock, 81, 0.5f);
  EXPECT_EQ(runMerge(in, in, {.alignEnabled = false, .alignOffset = 1.0f}), in);
}

TEST(MergeMixerTest, StereoBusKeepsTheChainsOnTheirSidesAtTheDefaultPans) {
  // Hard pans, centered balance: the matrix is the identity, bit for bit.
  const auto a = makeNoise(16 * kBlock, 91, 0.5f);
  const auto b = makeNoise(16 * kBlock, 92, 0.5f);
  const auto [l, r] = runBus(a, b, {.stereoBus = true});
  EXPECT_EQ(l, a);
  EXPECT_EQ(r, b);
}

TEST(MergeMixerTest, StereoBusPansWithTheImageStageLaw) {
  // Left chain to center, Right chain hard right, balance toward Left:
  // balance trims the chains, then constant-power pans place them.
  const auto a = makeNoise(16 * kBlock, 101, 0.25f);
  const auto b = makeNoise(16 * kBlock, 102, 0.25f);
  const auto [l, r] = runBus(a, b, {.balance = 0.25f, .panLeft = 0.5f, .stereoBus = true});
  const float balL = dbGain(6.0f), balR = dbGain(-6.0f);
  const float center = std::sqrt(0.5f);
  for (size_t i = 0; i < a.size(); ++i) {
    ASSERT_NEAR(l[i], balL * center * a[i], 1e-5f) << "sample " << i;
    ASSERT_NEAR(r[i], balL * center * a[i] + balR * b[i], 1e-5f) << "sample " << i;
  }
}

TEST(MergeMixerTest, StereoBusSoloAndPolarityActPerChain) {
  const auto a = makeNoise(16 * kBlock, 111, 0.5f);
  const auto b = makeNoise(16 * kBlock, 112, 0.5f);
  const auto [l, r] = runBus(a, b, {.soloLeft = true, .invertLeft = true, .stereoBus = true});
  for (size_t i = 0; i < a.size(); ++i) {
    ASSERT_EQ(l[i], -a[i]) << "sample " << i;
    ASSERT_EQ(r[i], 0.0f) << "sample " << i;
  }
}

TEST(MergeMixerTest, BandsSumAtUnityOnBothChannelsWhateverTheBus) {
  // A frequency split's bands are two parts of one signal: they sum back at
  // 1, not ½, on both channels even where the bus would be stereo (the pans
  // are inert), with solo and polarity acting per band before the sum.
  const auto low = makeNoise(16 * kBlock, 61, 0.25f);
  const auto high = makeNoise(16 * kBlock, 62, 0.25f);
  for (const bool stereoBus : {false, true}) {
    SCOPED_TRACE(stereoBus ? "stereo bus" : "mono bus");
    const auto sum = runMerge(
        low, high, {.panLeft = 0.3f, .panRight = 0.9f, .stereoBus = stereoBus, .bands = true});
    const auto lowOnly =
        runMerge(low, high, {.soloLeft = true, .stereoBus = stereoBus, .bands = true});
    const auto flipped =
        runMerge(low, high, {.invertRight = true, .stereoBus = stereoBus, .bands = true});
    for (size_t i = 0; i < low.size(); ++i) {
      ASSERT_EQ(sum[i], low[i] + high[i]) << "sample " << i;
      ASSERT_EQ(lowOnly[i], low[i]) << "sample " << i;
      ASSERT_EQ(flipped[i], low[i] - high[i]) << "sample " << i;
    }
  }
}

TEST(MergeMixerTest, BusWidthChangeGlides) {
  // DC on the left lane only. Stereo bus: 1 on the left channel, 0 on the
  // right. Folding to mono (a NAM enabled in the tail) must ramp both
  // channels to ½ over the smoother, never step.
  const std::vector<float> dc(8 * kBlock, 1.0f), silence(8 * kBlock, 0.0f);
  MergeMixer mixer;
  mixer.prepare(kFs, kBlock);
  mixer.snapTo({.stereoBus = true});
  auto [l, r] = runBus(mixer, dc, silence, {.stereoBus = true});
  const auto folded = runBus(mixer, dc, silence, {});
  l.insert(l.end(), folded.first.begin(), folded.first.end());
  r.insert(r.end(), folded.second.begin(), folded.second.end());

  const float rampStep = 0.5f / static_cast<float>(0.02 * kFs);
  for (const auto* ch : {&l, &r}) {
    float maxStep = 0.0f;
    for (size_t i = 1; i < ch->size(); ++i)
      maxStep = std::max(maxStep, std::abs((*ch)[i] - (*ch)[i - 1]));
    // The ramp's last sample lands on the target exactly, absorbing the
    // float rounding its steps accumulated near 1.0; allow for that.
    EXPECT_LE(maxStep, rampStep * 1.05f) << "bus width change stepped the waveform";
  }
  EXPECT_EQ(l.front(), 1.0f);
  EXPECT_EQ(r.front(), 0.0f);
  EXPECT_EQ(l.back(), 0.5f);
  EXPECT_EQ(r.back(), 0.5f);
}
