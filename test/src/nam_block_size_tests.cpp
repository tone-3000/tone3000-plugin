// NAM CPU vs the host's *promised* maximum block size (github issue #328).
//
// An A2 model copies a prepared-size stretch of every layer's history on
// each process() call, however few frames the call carries. An AUv3 host
// promises 4096 (maximumFramesToRender) while running 64-sample callbacks,
// so engines prepared from the promise made one NAM block cost ~3x what it
// costs in the app at the same buffer. NamEngine now caps what an instance
// is prepared for at kMaxInstanceBlockSize and feeds it larger blocks in
// slices. Same shape as ir_block_size_tests.cpp:
//  - CPU: the pinned gap is ~2.7x (promise 4096 vs 64 before the fix)
//    against ~1.2x after it, so a 2x bound leaves margin both ways, and
//    taking the fastest of several runs keeps a busy machine out of it;
//  - sound: the processor must render the same audio whatever block size
//    the host promises or actually delivers.
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

constexpr int kRealBlock = 64;

// A processor with one NAM block loaded and ready, prepared as a host that
// promised `promisedBlock` would prepare it.
std::unique_ptr<ChainTestProcessor> makeNamProcessor(int promisedBlock) {
  auto proc = std::make_unique<ChainTestProcessor>();
  proc->setPlayConfigDetails(2, 2, kFs, promisedBlock);
  proc->prepareToPlay(kFs, promisedBlock);

  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("blk-amp", 1, 100), nullptr);
  state.appendChild(lane, nullptr);
  proc->restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(*proc)) << "the NAM block never finished loading";
  return proc;
}

// Left-channel output of `proc` fed `in` on both channels in `callbackBlock`
// frame callbacks (the last one partial if the length doesn't divide).
std::vector<float> renderLeft(TONE3000Processor& proc, const std::vector<float>& in,
                              int callbackBlock) {
  const int total = static_cast<int>(in.size());
  std::vector<float> out(in.size(), 0.0f);
  juce::AudioBuffer<float> buffer(2, callbackBlock);
  juce::MidiBuffer midi;
  for (int off = 0; off < total; off += callbackBlock) {
    const int frames = std::min(callbackBlock, total - off);
    juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 2, frames);
    view.copyFrom(0, 0, in.data() + off, frames);
    view.copyFrom(1, 0, in.data() + off, frames);
    proc.processBlock(view, midi);
    std::copy(view.getReadPointer(0), view.getReadPointer(0) + frames, out.begin() + off);
  }
  return out;
}

// Wall time to push `seconds` of audio through a one-NAM-block chain in
// kRealBlock callbacks, after the host prepared it with `promisedBlock`.
double secondsToProcess(int promisedBlock, double seconds) {
  auto proc = makeNamProcessor(promisedBlock);
  const auto noise = makeNoise(kRealBlock, 99, 0.25f);
  juce::AudioBuffer<float> buffer(2, kRealBlock);
  juce::MidiBuffer midi;
  auto pump = [&](int calls) {
    for (int i = 0; i < calls; ++i) {
      buffer.copyFrom(0, 0, noise.data(), kRealBlock);
      buffer.copyFrom(1, 0, noise.data(), kRealBlock);
      proc->processBlock(buffer, midi);
    }
  };

  pump(static_cast<int>(0.25 * kFs / kRealBlock));  // warm-up
  const auto start = std::chrono::steady_clock::now();
  pump(static_cast<int>(seconds * kFs / kRealBlock));
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;

  EXPECT_GT(buffer.getMagnitude(0, 0, kRealBlock), 1e-4f) << "chain output is silent";
  return elapsed.count();
}

double fastestOf(int runs, int promisedBlock) {
  double best = 1e9;
  for (int i = 0; i < runs; ++i)
    best = std::min(best, secondsToProcess(promisedBlock, 1.0));
  return best;
}

}  // namespace

TEST(NamBlockSizeTest, NamCpuDoesNotScaleWithPromisedMaxBlockSize) {
  const double honest = fastestOf(3, kRealBlock);
  const double auv3 = fastestOf(3, 4096);
  EXPECT_LT(auv3, honest * 2.0)
      << "64-sample callbacks took " << auv3 << " s when the host promised 4096 vs " << honest
      << " s when it promised 64; NAM models are being sized from the promise again";
}

TEST(NamBlockSizeTest, NamSoundIsIndependentOfPromisedAndDeliveredBlockSize) {
  // Reference: a host that promises 64 and delivers 64. Against it: an
  // AUv3 host's 4096 promise with 64 delivered; a 512 host (two 256 slices
  // per call); a 1000 host (slices straddle the cap); and a 4096 host that
  // really delivers 4096 (16 slices per call). Models stream statefully, so
  // slicing is exact (the diff measures 0 on arm64); the bound is
  // NamEngineTest's slicing tolerance.
  struct Host {
    int promised;
    int delivered;
  };
  const Host reference{kRealBlock, kRealBlock};
  const Host others[] = {{4096, kRealBlock}, {512, 512}, {1000, 1000}, {4096, 4096}};

  const int total = 2 * static_cast<int>(kFs);
  const auto in = makeNoise(total, 2026, 0.25f);
  // Skip the block's install wet-fade and the normalization smoother.
  const size_t settled = 16384;

  auto refProc = makeNamProcessor(reference.promised);
  const auto expected = renderLeft(*refProc, in, reference.delivered);

  float peak = 0.0f;
  for (size_t i = settled; i < expected.size(); ++i)
    peak = std::max(peak, std::abs(expected[i]));
  ASSERT_GT(peak, 1e-3f) << "reference render is silent";

  for (const Host host : others) {
    auto proc = makeNamProcessor(host.promised);
    const auto actual = renderLeft(*proc, in, host.delivered);
    ASSERT_EQ(actual.size(), expected.size());

    float maxDiff = 0.0f;
    for (size_t i = settled; i < expected.size(); ++i)
      maxDiff = std::max(maxDiff, std::abs(actual[i] - expected[i]));
    EXPECT_LT(maxDiff, peak * 1e-5f)
        << "host promising " << host.promised << " and delivering " << host.delivered
        << " frames renders differently from 64/64 (max diff " << maxDiff << ", peak " << peak
        << ")";
  }
}
