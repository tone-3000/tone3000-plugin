#pragma once

// The handoff between the stream and the DSP. The stream moves audio in
// URB-sized chunks on the pump thread, whatever size each URB happens to be;
// the DSP runs fixed blocks of any size on its own thread. Two lock-free
// FIFOs join them: input frames wait in one until a whole block is there,
// and the DSP's output waits in the other until the stream sends it.
//
// The output FIFO starts primed with silence, and from then on every frame
// the stream pushes in it takes one out, so an input frame leaves as output
// exactly latencyFrames() later. That delay is two blocks and two chunks:
// the block filling up and a whole block period of compute time, each
// rounded out by a chunk because the stream moves audio a chunk at a time.
// A DSP that uses its entire block period is never late.
//
// A DSP that misses its deadline leaves the output short. The stream fills
// the missing frames (counted as late) with the last frame sent, faded to
// silence over kConcealFrames, fades the output back in over as many when it
// resumes, and drops the missing frames when they arrive. A block whose
// every frame has already gone out as silence is not computed at all, so a DSP that fell behind (or started late) catches up
// at once. Either way, every frame that does play keeps the exact delay.
//
// Interleaved float frames at the stream's own channel counts. One producer
// and one consumer per FIFO; nothing here locks or allocates after
// construction.

#include <atomic>
#include <cstdint>
#include <vector>

#include "AudioRing.h"

namespace t3k::usb {

class DspBlockQueue {
 public:
  /** Length of the fades either side of a gap: under a millisecond, short
      enough to keep a gap a gap, long enough not to click. */
  static constexpr int kConcealFrames = 32;

  DspBlockQueue(int inChannels, int outChannels, int blockFrames, int maxChunkFrames);

  int blockFrames() const { return blockFrames_; }
  /** Input-to-output delay through the queue, in frames. */
  int latencyFrames() const { return latencyFrames_; }

  /** Empty both FIFOs and prime the output. Neither side may be running. */
  void reset();

  /** Stream side: push frames of input, take as many of output. True when
      a whole block is waiting for the DSP. */
  bool exchange(const float* in, float* out, int frames);

  /** DSP side: take the next block of input whose output can still be on
      time, passing over any that cannot. */
  bool takeBlock(float* in);
  /** DSP side: hand back the block's output. */
  void putBlock(const float* out);

  /** Output frames sent as silence because the DSP was late, and the
      exchanges they fell in (each one an audible gap). */
  uint64_t lateFrames() const { return late_.load(std::memory_order_relaxed); }
  uint64_t lateChunks() const { return lateChunks_.load(std::memory_order_relaxed); }
  /** Input frames lost because the input FIFO was full. */
  uint64_t droppedFrames() const { return dropped_.load(std::memory_order_relaxed); }
  /** Blocks passed over because their output time had already gone. */
  uint64_t skippedBlocks() const { return skipped_.load(std::memory_order_relaxed); }

 private:
  int inChannels_;
  int outChannels_;
  int blockFrames_;
  int latencyFrames_;
  AudioRing input_;
  AudioRing output_;
  std::vector<float> silence_;
  // Stream side: the last frame sent before a gap, how far into the gap's
  // fade-out the stream is, and how much fade-in is left after it.
  std::vector<float> last_;
  int gap_ = 0;
  int fadeIn_ = 0;

  // Stream side. owed_: frames sent as silence whose output is still to
  // arrive (to be dropped then), net of the frames that never will.
  int64_t owed_ = 0;
  uint64_t neverSeen_ = 0;
  // Output frames sent so far, read by the DSP side to tell a block whose
  // time has passed.
  std::atomic<uint64_t> sent_{0};
  // DSP side: input frames taken or passed over so far.
  uint64_t taken_ = 0;
  // Output frames that will never arrive: dropped input, skipped blocks.
  std::atomic<uint64_t> neverFrames_{0};

  std::atomic<uint64_t> late_{0};
  std::atomic<uint64_t> lateChunks_{0};
  std::atomic<uint64_t> dropped_{0};
  std::atomic<uint64_t> skipped_{0};
};

}  // namespace t3k::usb
