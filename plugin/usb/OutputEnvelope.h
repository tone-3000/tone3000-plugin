#pragma once

// Gain on everything the stream sends. Silent through the start (while the
// capture ring aligns and the DSP's first blocks settle), then a short ramp
// in; on stop, a short ramp out. Starting, stopping and changing the buffer
// size then never cut the signal mid-waveform.

#include <atomic>

namespace t3k::usb {

class OutputEnvelope {
 public:
  /** Before the stream runs: silence for holdFrames, then ramp in over
      rampFrames. */
  void start(int holdFrames, int rampFrames);

  /** Any thread: ramp out over the start's rampFrames, then send silence. */
  void fadeOut() { fadeOutRequested_.store(true, std::memory_order_release); }
  /** Any thread: faded out, and sending silence. */
  bool silent() const { return silent_.load(std::memory_order_acquire); }

  /** Stream thread: scale interleaved frames in place. */
  void apply(float* frames, int count, int channels);

 private:
  int hold_ = 0;
  int ramp_ = 1;
  int position_ = 0;  // gain is position_ / ramp_
  std::atomic<bool> fadeOutRequested_{false};
  std::atomic<bool> silent_{true};
};

}  // namespace t3k::usb
