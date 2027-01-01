// IrConvolver, the engine behind every cab IR and the head of every reverb.
//
// The reference is the definition of a convolution, summed in double
// precision. Everything else the convolver promises is exact, so it is
// compared bit for bit: the output doesn't depend on how the stream is cut
// into callbacks, and convolving two equal channels once changes nothing.
#include "IrConvolver.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <utility>
#include <vector>

namespace {

using Signal = std::vector<float>;

juce::AudioBuffer<float> toBuffer(const std::vector<Signal>& channels) {
  juce::AudioBuffer<float> buffer(static_cast<int>(channels.size()),
                                  static_cast<int>(channels.front().size()));
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    buffer.copyFrom(ch, 0, channels[static_cast<size_t>(ch)].data(), buffer.getNumSamples());
  return buffer;
}

// Decaying noise, the shape of a cab IR.
Signal makeIr(int taps, unsigned seed) {
  auto ir = makeNoise(taps, seed);
  for (int i = 0; i < taps; ++i)
    ir[static_cast<size_t>(i)] *=
        std::exp(-4.0f * static_cast<float>(i) / static_cast<float>(taps));
  return ir;
}

// Streams `in` through the convolver, `nextBlock()` frames at a time.
template <typename Fn>
std::vector<Signal> render(IrConvolver& convolver, const std::vector<Signal>& in, Fn&& nextBlock) {
  auto buffer = toBuffer(in);
  const int total = buffer.getNumSamples();
  for (int at = 0, frames = 0; at < total; at += frames) {
    frames = std::min(nextBlock(), total - at);
    convolver.process({buffer.getArrayOfWritePointers(), in.size(), static_cast<size_t>(at),
                       static_cast<size_t>(frames)});
  }
  std::vector<Signal> out;
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    out.emplace_back(buffer.getReadPointer(ch), buffer.getReadPointer(ch) + total);
  return out;
}

Signal renderMono(const Signal& ir, const Signal& in, int blockSize) {
  IrConvolver convolver(toBuffer({ir}));
  return render(convolver, {in}, [=] { return blockSize; }).front();
}

}  // namespace

TEST(IrConvolverTest, MatchesTheDefinitionOfConvolution) {
  // Lengths around the edges of the FIR part and of the partitions.
  constexpr int kBlock = IrConvolver::kBlock;
  const auto in = makeNoise(9000, 1, 0.5f);
  for (int taps :
       {1, 2, kBlock - 1, kBlock, kBlock + 1, 2 * kBlock, 2 * kBlock + 1, 3 * kBlock + 100, 4801}) {
    const auto ir = makeIr(taps, 2);
    const auto out = renderMono(ir, in, 64);
    double worst = 0.0, peak = 0.0;
    for (size_t n = 0; n < in.size(); ++n) {
      ASSERT_TRUE(std::isfinite(out[n])) << taps << " taps, sample " << n;
      double expected = 0.0;
      for (size_t k = 0; k < std::min(ir.size(), n + 1); ++k)
        expected += static_cast<double>(ir[k]) * in[n - k];
      peak = std::max(peak, std::abs(expected));
      worst = std::max(worst, std::abs(out[n] - expected));
    }
    EXPECT_LT(worst, peak * 1e-6) << taps << " taps";
  }
}

TEST(IrConvolverTest, OutputDoesNotDependOnCallbackSizes) {
  const auto ir = makeIr(24000, 3);
  const auto in = makeNoise(60000, 4, 0.5f);
  const auto expected = renderMono(ir, in, 64);
  for (int blockSize : {1, 16, 17, 48, 70, 256, 441, 1000, 8192})
    EXPECT_EQ(renderMono(ir, in, blockSize), expected) << "blocks of " << blockSize;

  std::mt19937 rng(5);
  std::uniform_int_distribution<int> anySize(1, 600);
  IrConvolver convolver(toBuffer({ir}));
  EXPECT_EQ(render(convolver, {in}, [&] { return anySize(rng); }).front(), expected);
}

TEST(IrConvolverTest, EqualChannelsSplitAndJoinWithoutATrace) {
  // Channel 1 equals channel 0, leaves it for a while, and comes back for
  // longer than the convolver remembers, twice. Each channel must come out
  // as if it had been alone. The channels are equal again from the start of a
  // callback, which with the larger ones is longer than that memory.
  const auto left = makeNoise(96000, 7, 0.5f);
  auto right = left;
  const auto other = makeNoise(96000, 8, 0.5f);
  for (auto [start, end] : {std::pair(10007, 4 * 4096), std::pair(50021, 14 * 4096)})
    std::copy(other.begin() + start, other.begin() + end, right.begin() + start);

  for (int taps : {200, 1200, 5000})
    for (int blockSize : {64, 1024, 4096}) {
      const auto ir = makeIr(taps, 6);
      IrConvolver convolver(toBuffer({ir}));
      const auto out = render(convolver, {left, right}, [=] { return blockSize; });
      EXPECT_EQ(out[0], renderMono(ir, left, 64)) << taps << " taps, blocks of " << blockSize;
      EXPECT_EQ(out[1], renderMono(ir, right, 64)) << taps << " taps, blocks of " << blockSize;
    }
}

TEST(IrConvolverTest, StereoIrKeepsItsChannelsApart) {
  const auto irLeft = makeIr(3000, 9), irRight = makeIr(3000, 10);
  const auto in = makeNoise(20000, 11, 0.5f);
  IrConvolver convolver(toBuffer({irLeft, irRight}));
  const auto out = render(convolver, {in, in}, [] { return 128; });
  EXPECT_EQ(out[0], renderMono(irLeft, in, 128));
  EXPECT_EQ(out[1], renderMono(irRight, in, 128));
  convolver.reset();
  EXPECT_EQ(render(convolver, {in, in}, [] { return 73; }), out);
}

TEST(IrConvolverTest, ResetForgetsEverything) {
  const auto ir = makeIr(3000, 12);
  const auto in = makeNoise(20000, 13, 0.5f), other = makeNoise(20000, 14, 0.5f);
  IrConvolver convolver(toBuffer({ir}));
  render(convolver, {other, in}, [] { return 100; });
  convolver.reset();
  const auto out = render(convolver, {in, in}, [] { return 100; });
  EXPECT_EQ(out[0], renderMono(ir, in, 100));
  EXPECT_EQ(out[1], out[0]);
}
