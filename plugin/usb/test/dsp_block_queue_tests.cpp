// DspBlockQueue: fixed latency between URB-sized chunks and DSP blocks.

#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

#include "DspBlockQueue.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

// Drives the queue the way the device does, on one thread with a frame
// clock: the stream exchanges chunks, and a DSP that copies input to output
// finishes each block computeFrames after it became ready (serially, like
// one thread). Input frame k carries the value k + 1; outputs are recorded.
struct Harness {
  DspBlockQueue queue;
  int computeFrames;
  long now = 0;  // frames exchanged so far
  std::deque<long> pending;  // when each taken block will be done
  std::deque<std::vector<float>> computing;
  std::vector<float> output;
  // Output frames the gap fades touched: the fill and the fade-in after it.
  std::vector<bool> faded;
  long busyUntil = 0;

  Harness(int block, int maxChunk, int compute)
      : queue(1, 1, block, maxChunk), computeFrames(compute) {}

  void exchange(int frames) {
    // Deliver every block the DSP has finished by now.
    while (!pending.empty() && pending.front() <= now) {
      queue.putBlock(computing.front().data());
      pending.pop_front();
      computing.pop_front();
    }
    std::vector<float> in(static_cast<size_t>(frames)), out(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i) in[static_cast<size_t>(i)] = static_cast<float>(now + i + 1);
    const uint64_t lateBefore = queue.lateFrames();
    const bool ready = queue.exchange(in.data(), out.data(), frames);
    output.insert(output.end(), out.begin(), out.end());
    const auto late = static_cast<long>(queue.lateFrames() - lateBefore);
    faded.resize(output.size() + DspBlockQueue::kConcealFrames, false);
    if (late > 0)
      std::fill(faded.end() - DspBlockQueue::kConcealFrames - late, faded.end(), true);
    now += frames;
    if (!ready) return;
    std::vector<float> block(static_cast<size_t>(queue.blockFrames()));
    while (queue.takeBlock(block.data())) {
      busyUntil = std::max(busyUntil, now) + computeFrames;
      pending.push_back(busyUntil);
      computing.push_back(block);
    }
  }

  // Every output frame outside a gap's fades that is not silence is its
  // input exactly latency later.
  void expectDelay(long latency) const {
    for (size_t i = 0; i < output.size(); ++i) {
      if (output[i] == 0.0f || (i < faded.size() && faded[i])) continue;
      ASSERT_EQ(static_cast<long>(i) - (static_cast<long>(output[i]) - 1), latency)
          << "output frame " << i;
    }
  }
};

TEST(DspBlockQueue, LatencyIsTwoBlocksAndTwoChunks) {
  DspBlockQueue queue(2, 2, 128, 49);
  EXPECT_EQ(queue.latencyFrames(), 2 * 128 + 2 * 49);
}

TEST(DspBlockQueue, AFullBlockOfComputeTimeIsNeverLate) {
  // Blocks larger and smaller than the chunk, chunks varying by a frame as
  // feedback pacing makes them; the DSP uses its whole block period.
  for (int block : {32, 64, 128, 256, 1024}) {
    Harness h(block, 49, block);
    const int chunks[] = {48, 47, 49, 48};
    for (int i = 0; i < 4000; ++i) h.exchange(chunks[i % 4]);
    EXPECT_EQ(h.queue.lateFrames(), 0u) << "block " << block;
    EXPECT_EQ(h.queue.droppedFrames(), 0u) << "block " << block;
    h.expectDelay(h.queue.latencyFrames());
    // The output is the input, not silence, once the priming has played.
    EXPECT_NE(h.output.back(), 0.0f);
  }
}

TEST(DspBlockQueue, ALateBlockIsSilenceAndTheDelayRecovers) {
  Harness h(128, 48, 64);
  for (int i = 0; i < 100; ++i) h.exchange(48);
  // One stall: the DSP takes four block periods over the next block.
  h.busyUntil = h.now + 4 * 128;
  for (int i = 0; i < 400; ++i) h.exchange(48);
  EXPECT_GT(h.queue.lateFrames(), 0u);
  EXPECT_EQ(h.queue.droppedFrames(), 0u);
  // Late frames went out as silence; everything else kept the exact delay.
  h.expectDelay(h.queue.latencyFrames());
  EXPECT_NE(h.output.back(), 0.0f);
}

// The DSP thread starts after the stream (or stalls for a long while):
// blocks whose time has passed are skipped rather than computed, the queue
// is back on time within a few blocks, and the delay is exact again.
TEST(DspBlockQueue, ADspThatStartsLateCatchesUpAtOnce) {
  Harness h(128, 48, 64);
  // 300 ms with no DSP: the stream runs, the DSP does not take anything.
  for (int i = 0; i < 300; ++i) {
    std::vector<float> in(48), out(48);
    for (int f = 0; f < 48; ++f) in[static_cast<size_t>(f)] = static_cast<float>(h.now + f + 1);
    h.queue.exchange(in.data(), out.data(), 48);
    h.output.insert(h.output.end(), out.begin(), out.end());
    h.now += 48;
  }
  const uint64_t lateBefore = h.queue.lateFrames();
  for (int i = 0; i < 1000; ++i) h.exchange(48);
  EXPECT_GT(h.queue.skippedBlocks(), 100u);
  EXPECT_EQ(h.queue.droppedFrames(), 0u);
  // Back on time within a few blocks of the DSP starting.
  EXPECT_LT(h.queue.lateFrames() - lateBefore, 4u * 128u);
  h.expectDelay(h.queue.latencyFrames());
  EXPECT_NE(h.output.back(), 0.0f);
}

// A gap fades out from the last frame sent and back in when the output
// resumes: on a steady signal, no step anywhere is bigger than one fade step.
TEST(DspBlockQueue, AGapFadesOutAndBackIn) {
  DspBlockQueue queue(1, 1, 64, 48);
  std::vector<float> in(48, 1.0f), out(48), block(64);
  std::vector<float> sent;
  for (int i = 0; i < 400; ++i) {
    const bool stalled = i >= 200 && i < 220;
    queue.exchange(in.data(), out.data(), 48);
    sent.insert(sent.end(), out.begin(), out.end());
    while (!stalled && queue.takeBlock(block.data())) queue.putBlock(block.data());
  }
  EXPECT_GT(queue.lateChunks(), 0u);
  const auto steady = std::find(sent.begin(), sent.end(), 1.0f) - sent.begin();
  float largestStep = 0.0f;
  for (size_t i = static_cast<size_t>(steady) + 1; i < sent.size(); ++i)
    largestStep = std::max(largestStep, std::abs(sent[i] - sent[i - 1]));
  EXPECT_LE(largestStep, 1.0f / DspBlockQueue::kConcealFrames + 1e-6f);
  EXPECT_EQ(sent.back(), 1.0f);
}

TEST(DspBlockQueue, ResetPrimesSilenceAgain) {
  DspBlockQueue queue(1, 1, 64, 48);
  std::vector<float> in(48, 1.0f), out(48, -1.0f);
  queue.exchange(in.data(), out.data(), 48);
  queue.reset();
  for (int i = 0; i < queue.latencyFrames() / 48; ++i) {
    queue.exchange(in.data(), out.data(), 48);
    for (float v : out) ASSERT_EQ(v, 0.0f);
  }
}

// The DSP stops for longer than the input FIFO holds (a preset load that
// blocks its thread): input is dropped, and when the DSP comes back the
// queue passes over what is late and carries on at the same delay.
TEST(DspBlockQueue, RecoversAfterTheInputOverflows) {
  const int block = 128;
  DspBlockQueue queue(1, 1, block, 49);
  std::vector<float> in(48), out(48), work(static_cast<size_t>(block));
  long sent = 0;
  const auto exchange = [&] {
    for (int i = 0; i < 48; ++i) in[static_cast<size_t>(i)] = static_cast<float>(sent + i + 1);
    queue.exchange(in.data(), out.data(), 48);
    sent += 48;
  };
  const auto runDsp = [&] {
    while (queue.takeBlock(work.data())) queue.putBlock(work.data());
  };
  for (int i = 0; i < 100; ++i) {
    exchange();
    runDsp();
  }
  for (int i = 0; i < 2000; ++i) exchange();  // 96000 frames with no DSP
  EXPECT_GT(queue.droppedFrames(), 0u);

  const uint64_t skippedBefore = queue.skippedBlocks();
  for (int i = 0; i < 200; ++i) {
    exchange();
    runDsp();
  }
  EXPECT_GT(queue.skippedBlocks(), skippedBefore);
  // Caught up: blocks are computed again, none passed over, none late, and
  // each output frame is its input the queue's latency later.
  const uint64_t skipped = queue.skippedBlocks();
  const uint64_t late = queue.lateFrames();
  for (int i = 0; i < 200; ++i) {
    exchange();
    runDsp();
  }
  EXPECT_EQ(queue.skippedBlocks(), skipped);
  EXPECT_EQ(queue.lateFrames(), late);
  EXPECT_EQ(static_cast<long>(out[47]), sent - queue.latencyFrames());
}

}  // namespace
}  // namespace t3k::usb
