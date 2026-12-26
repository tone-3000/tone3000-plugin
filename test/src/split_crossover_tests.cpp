// SplitCrossover tests
//
// The frequency split's crossover (SplitCrossover.h) on its own, with no
// processor around it:
//
//   - at every slope and at the base and the highest oversampled chain rate,
//     the two bands sum to an allpass: flat magnitude, from the lowest
//     frequency to near Nyquist,
//   - each band sits at -6 dB at the crossover frequency (the bilinear warp
//     is pinned there) and falls at its slope's rate beyond it,
//   - at 12 dB/oct the high band leaves inverted (the LR2 convention that
//     keeps the plain sum flat); at 24 and 48 it leaves in phase,
//   - the frequency is clamped to its range and glides without a step, a
//     slope change crossfades without a step, and a change arriving
//     mid-fade waits for the fade,
//   - snapTo starts from rest.
#include "SplitCrossover.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <iterator>
#include <vector>

namespace {

constexpr int kBlock = 512;
constexpr SplitSlope kSlopes[] = {SplitSlope::db12, SplitSlope::db24, SplitSlope::db48};
constexpr int kSlopeDb[] = {12, 24, 48};

struct Bands {
  std::vector<float> low, high;
};

// Streams `in` through `xo` at fixed params, in blocks.
Bands split(SplitCrossover& xo, const std::vector<float>& in, const SplitCrossoverParams& params) {
  Bands out{in, std::vector<float>(in.size(), 0.0f)};
  for (size_t off = 0; off < in.size(); off += kBlock) {
    const int n = static_cast<int>(std::min<size_t>(kBlock, in.size() - off));
    xo.process(out.low.data() + off, out.high.data() + off, n, params);
  }
  return out;
}

// Each band's impulse response, from rest, long enough to have decayed.
Bands impulseResponse(double rate, const SplitCrossoverParams& params, int length) {
  SplitCrossover xo;
  xo.prepare(rate);
  xo.snapTo(params);
  std::vector<float> impulse(static_cast<size_t>(length), 0.0f);
  impulse[0] = 1.0f;
  return split(xo, impulse, params);
}

// The frequency response of an impulse response at `hz` (its DTFT).
std::complex<double> responseAt(const std::vector<float>& h, double hz, double rate) {
  std::complex<double> acc{0.0, 0.0};
  const double w = 2.0 * kPi * hz / rate;
  for (size_t n = 0; n < h.size(); ++n)
    acc += static_cast<double>(h[n]) * std::polar(1.0, -w * static_cast<double>(n));
  return acc;
}

double toDb(double magnitude) { return 20.0 * std::log10(std::max(magnitude, 1e-12)); }

std::vector<float> sumOf(const Bands& b) {
  std::vector<float> s(b.low.size());
  for (size_t i = 0; i < s.size(); ++i)
    s[i] = b.low[i] + b.high[i];
  return s;
}

float maxStep(const std::vector<float>& x, size_t from = 1) {
  float step = 0.0f;
  for (size_t i = std::max<size_t>(from, 1); i < x.size(); ++i)
    step = std::max(step, std::abs(x[i] - x[i - 1]));
  return step;
}

}  // namespace

TEST(SplitCrossoverTest, BandsSumFlatAtEverySlopeAndRate) {
  for (const double rate : {48000.0, 384000.0}) {
    for (size_t s = 0; s < std::size(kSlopes); ++s) {
      for (const float fc : {40.0f, 250.0f, 2000.0f, 8000.0f}) {
        SCOPED_TRACE(::testing::Message()
                     << rate << " Hz, " << kSlopeDb[s] << " dB/oct, " << fc << " Hz");
        // Long enough for the slowest case to decay below float precision
        // (LR8 at 40 Hz: its Q 1.3 section's envelope falls by e every
        // ~10 ms).
        const int length = static_cast<int>(rate * 0.5);
        const auto ir = impulseResponse(rate, {fc, kSlopes[s]}, length);
        const auto sum = sumOf(ir);
        const double f = fc;
        for (const double hz : {20.0, 0.5 * f, f, 2.0 * f, 5000.0, 15000.0})
          EXPECT_NEAR(toDb(std::abs(responseAt(sum, hz, rate))), 0.0, 0.01) << "at " << hz << " Hz";
        // Both bands -6 dB at the crossover frequency.
        EXPECT_NEAR(std::abs(responseAt(ir.low, fc, rate)), 0.5, 1e-3);
        EXPECT_NEAR(std::abs(responseAt(ir.high, fc, rate)), 0.5, 1e-3);
      }
    }
  }
}

TEST(SplitCrossoverTest, BandsFallAtTheirSlope) {
  // Two octaves past the crossover a Linkwitz-Riley band is down by about
  // twice its slope: its magnitude is 1 / (1 + 4^2N) in the analog
  // prototype, 20·log10(1 + 4^2N) dB down. (At 250 Hz the bilinear warp at
  // 1 kHz moves that by under 0.1 dB, even at 48 dB/oct.)
  constexpr double rate = 48000.0, fc = 250.0;
  for (size_t s = 0; s < std::size(kSlopes); ++s) {
    SCOPED_TRACE(::testing::Message() << kSlopeDb[s] << " dB/oct");
    const auto ir =
        impulseResponse(rate, {static_cast<float>(fc), kSlopes[s]}, static_cast<int>(rate));
    const int order = SplitCrossover::butterworthOrder(kSlopes[s]);
    const double expected = -20.0 * std::log10(1.0 + std::pow(4.0, 2 * order));
    EXPECT_NEAR(expected, -2.0 * kSlopeDb[s], 0.7) << "about twice the slope";
    EXPECT_NEAR(toDb(std::abs(responseAt(ir.low, 4.0 * fc, rate))), expected, 0.2);
    EXPECT_NEAR(toDb(std::abs(responseAt(ir.high, fc / 4.0, rate))), expected, 0.2);
    // The analog prototype the UI draws agrees.
    EXPECT_NEAR(toDb(SplitCrossover::lowMagnitude(4.0 * fc, fc, kSlopes[s])), expected, 1e-9);
    EXPECT_NEAR(SplitCrossover::lowMagnitude(fc, fc, kSlopes[s]) +
                    SplitCrossover::highMagnitude(fc, fc, kSlopes[s]),
                1.0, 1e-12);
  }
}

TEST(SplitCrossoverTest, TwelveDbHighBandLeavesInverted) {
  // Far above the crossover the high band is the input: inverted at
  // 12 dB/oct (LR2: the bands are 180° apart, so the high one is flipped to
  // keep the plain sum flat), in phase at 24 and 48. Far below, the low band
  // is the input, in phase, at every slope.
  // (Six octaves out either way: the steepest slope's phase has settled.)
  constexpr double rate = 48000.0;
  for (size_t s = 0; s < std::size(kSlopes); ++s) {
    SCOPED_TRACE(::testing::Message() << kSlopeDb[s] << " dB/oct");
    const auto lowSplit = impulseResponse(rate, {100.0f, kSlopes[s]}, static_cast<int>(rate));
    const auto highSplit = impulseResponse(rate, {4000.0f, kSlopes[s]}, static_cast<int>(rate));
    const double sign = kSlopes[s] == SplitSlope::db12 ? -1.0 : 1.0;
    EXPECT_GT(sign * responseAt(lowSplit.high, 6400.0, rate).real(), 0.95);
    EXPECT_GT(responseAt(highSplit.low, 62.5, rate).real(), 0.95);
  }
}

TEST(SplitCrossoverTest, FrequencyIsClampedToItsRange) {
  SplitCrossover xo;
  xo.prepare(48000.0);
  xo.snapTo({10.0f, SplitSlope::db24});
  EXPECT_FLOAT_EQ(xo.currentFrequency(), SplitCrossover::kMinHz);
  xo.snapTo({20000.0f, SplitSlope::db24});
  EXPECT_FLOAT_EQ(xo.currentFrequency(), SplitCrossover::kMaxHz);
  xo.snapTo({std::nanf(""), SplitSlope::db24});
  EXPECT_FLOAT_EQ(xo.currentFrequency(), SplitCrossover::kDefaultHz);
}

TEST(SplitCrossoverTest, SmallMovesGlideAndALargeRetuneKeepsTheLatestRequest) {
  SplitCrossover xo;
  xo.prepare(48000.0);
  xo.snapTo({250.0f, SplitSlope::db24});
  const std::vector<float> block(kBlock);
  split(xo, block, {400.0f, SplitSlope::db24});
  EXPECT_GT(xo.currentFrequency(), 250.0f);
  EXPECT_LT(xo.currentFrequency(), 400.0f);
  split(xo, block, {4000.0f, SplitSlope::db24});
  split(xo, block, {80.0f, SplitSlope::db12});
  split(xo, std::vector<float>(12 * kBlock), {120.0f, SplitSlope::db48});
  EXPECT_NEAR(xo.currentFrequency(), 120.0f, 0.01f);
  EXPECT_FALSE(xo.slopeFading());
}

TEST(SplitCrossoverTest, FrequencyMovesGlideWithoutAStep) {
  // A steady tone while the frequency jumps a decade each way: the bands
  // reshape over the glide, but no sample steps further than the tone's own
  // slope allows (a coefficient snap would click).
  constexpr double rate = 48000.0;
  const auto tone = makeSine(48 * kBlock, 440.0, 0.5f);
  const float toneStep = maxStep(tone);
  SplitCrossover xo;
  xo.prepare(rate);
  SplitCrossoverParams params{200.0f, SplitSlope::db24};
  xo.snapTo(params);

  Bands out{tone, std::vector<float>(tone.size(), 0.0f)};
  for (size_t off = 0; off < tone.size(); off += kBlock) {
    if (off == 8 * kBlock) params.frequencyHz = 4000.0f;
    if (off == 24 * kBlock) params.frequencyHz = 100.0f;
    xo.process(out.low.data() + off, out.high.data() + off, kBlock, params);
  }
  EXPECT_LE(maxStep(out.low, 4 * kBlock), toneStep * 1.5f);
  EXPECT_LE(maxStep(out.high, 4 * kBlock), toneStep * 1.5f);
  EXPECT_LE(maxStep(sumOf(out), 4 * kBlock), toneStep * 1.5f);
  // The glide lands: 50 ms is well inside the 16 blocks the last move had.
  EXPECT_NEAR(xo.currentFrequency(), 100.0f, 0.01f);
}

TEST(SplitCrossoverTest, SlopeChangeCrossfadesAndAChangeMidFadeWaits) {
  constexpr double rate = 48000.0;
  const auto tone = makeSine(40 * kBlock, 300.0, 0.5f);
  const float toneStep = maxStep(tone);
  SplitCrossover xo;
  xo.prepare(rate);
  SplitCrossoverParams params{300.0f, SplitSlope::db24};
  xo.snapTo(params);

  Bands out{tone, std::vector<float>(tone.size(), 0.0f)};
  bool fadingAfterFirst = false, fadingAfterSecond = false;
  for (size_t off = 0; off < tone.size(); off += kBlock) {
    if (off == 8 * kBlock) params.slope = SplitSlope::db48;
    if (off == 9 * kBlock) params.slope = SplitSlope::db12;  // mid-fade: waits
    xo.process(out.low.data() + off, out.high.data() + off, kBlock, params);
    if (off == 8 * kBlock) fadingAfterFirst = xo.slopeFading();
    if (off == 12 * kBlock) fadingAfterSecond = xo.slopeFading();
  }
  // 30 ms = 1440 samples: the first fade runs from block 8 into block 10,
  // the waiting change then fades from block 11 into block 13.
  EXPECT_TRUE(fadingAfterFirst);
  EXPECT_TRUE(fadingAfterSecond) << "the change that arrived mid-fade never started";
  EXPECT_FALSE(xo.slopeFading());
  EXPECT_LE(maxStep(out.low, 4 * kBlock), toneStep * 1.5f);
  EXPECT_LE(maxStep(out.high, 4 * kBlock), toneStep * 1.5f);

  // Settled on 12 dB/oct: the same output as a crossover that started there
  // (the incoming slope's state has long caught up with the signal).
  SplitCrossover fresh;
  fresh.prepare(rate);
  fresh.snapTo({300.0f, SplitSlope::db12});
  const auto reference = split(fresh, tone, {300.0f, SplitSlope::db12});
  for (size_t i = 30 * kBlock; i < tone.size(); ++i) {
    ASSERT_NEAR(out.low[i], reference.low[i], 1e-4f) << "sample " << i;
    ASSERT_NEAR(out.high[i], reference.high[i], 1e-4f) << "sample " << i;
  }
}

TEST(SplitCrossoverTest, SettledOnlyWithNothingLeftToMove) {
  constexpr double rate = 48000.0;
  const SplitCrossoverParams params{800.0f, SplitSlope::db24};
  SplitCrossover x;
  x.prepare(rate);
  EXPECT_FALSE(x.isSettledAt(params));
  x.snapTo(params);
  EXPECT_TRUE(x.isSettledAt(params));
  EXPECT_FALSE(x.isSettledAt({900.0f, SplitSlope::db24}));
  EXPECT_FALSE(x.isSettledAt({800.0f, SplitSlope::db48}));

  // A glide, a jump and a slope change are all still moving after one block.
  const auto noise = makeNoise(kBlock, 9, 0.5f);
  for (const SplitCrossoverParams next : {SplitCrossoverParams{900.0f, SplitSlope::db24},
                                          SplitCrossoverParams{4000.0f, SplitSlope::db24},
                                          SplitCrossoverParams{4000.0f, SplitSlope::db12}}) {
    split(x, noise, next);
    EXPECT_FALSE(x.isSettledAt(next));
    split(x, makeNoise(16 * kBlock, 10, 0.5f), next);
    EXPECT_TRUE(x.isSettledAt(next));
  }
}

TEST(SplitCrossoverTest, SnapToStartsFromRest) {
  // A crossover that ran on a signal, snapped, gives exactly what a fresh one
  // gives on the next input.
  constexpr double rate = 48000.0;
  const SplitCrossoverParams params{800.0f, SplitSlope::db48};
  SplitCrossover used;
  used.prepare(rate);
  used.snapTo({120.0f, SplitSlope::db12});
  split(used, makeNoise(8 * kBlock, 7, 0.5f), {120.0f, SplitSlope::db12});
  used.snapTo(params);

  SplitCrossover fresh;
  fresh.prepare(rate);
  fresh.snapTo(params);

  const auto in = makeNoise(8 * kBlock, 8, 0.5f);
  const auto a = split(used, in, params);
  const auto b = split(fresh, in, params);
  EXPECT_EQ(a.low, b.low);
  EXPECT_EQ(a.high, b.high);
}
