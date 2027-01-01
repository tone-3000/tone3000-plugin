#include "DspBlockQueue.h"

#include <algorithm>
#include <cstring>

namespace t3k::usb {
namespace {

const uint8_t* bytes(const float* p) { return reinterpret_cast<const uint8_t*>(p); }
uint8_t* bytes(float* p) { return reinterpret_cast<uint8_t*>(p); }

// Input waits here while the DSP thread starts or stalls; this much (about
// 0.7 s at 48 kHz) covers both, so input is only dropped when the DSP has
// stopped for good.
constexpr int kInputFrames = 32768;

}  // namespace

DspBlockQueue::DspBlockQueue(int inChannels, int outChannels, int blockFrames,
                             int maxChunkFrames)
    : inChannels_(std::max(inChannels, 1)),
      outChannels_(std::max(outChannels, 1)),
      blockFrames_(std::max(blockFrames, 1)),
      latencyFrames_(2 * blockFrames_ + 2 * std::max(maxChunkFrames, 1)),
      input_(static_cast<size_t>(std::max(kInputFrames, 4 * latencyFrames_)),
             inChannels_ * static_cast<int>(sizeof(float))),
      output_(static_cast<size_t>(2 * latencyFrames_ + blockFrames_),
              outChannels_ * static_cast<int>(sizeof(float))),
      silence_(static_cast<size_t>(latencyFrames_) * static_cast<size_t>(outChannels_), 0.0f),
      last_(static_cast<size_t>(outChannels_), 0.0f) {
  reset();
}

void DspBlockQueue::reset() {
  input_.clear();
  output_.clear();
  output_.write(bytes(silence_.data()), static_cast<size_t>(latencyFrames_));
  owed_ = 0;
  neverSeen_ = 0;
  sent_.store(0, std::memory_order_relaxed);
  taken_ = 0;
  neverFrames_.store(0, std::memory_order_relaxed);
  std::fill(last_.begin(), last_.end(), 0.0f);
  gap_ = kConcealFrames;
  fadeIn_ = 0;
}

bool DspBlockQueue::exchange(const float* in, float* out, int frames) {
  const size_t n = static_cast<size_t>(std::max(frames, 0));
  const size_t accepted = input_.write(bytes(in), n);
  if (accepted < n) {
    dropped_.fetch_add(n - accepted, std::memory_order_release);
    neverFrames_.fetch_add(n - accepted, std::memory_order_relaxed);
  }

  // Output whose slot already went out as silence is past due: drop it, so
  // every frame that does play keeps the exact delay. Frames that will
  // never arrive are no longer owed.
  const uint64_t never = neverFrames_.load(std::memory_order_acquire);
  owed_ -= static_cast<int64_t>(never - neverSeen_);
  neverSeen_ = never;
  if (owed_ > 0) owed_ -= static_cast<int64_t>(output_.skip(static_cast<size_t>(owed_)));

  const size_t got = output_.read(bytes(out), n);
  const auto channels = static_cast<size_t>(outChannels_);
  for (size_t f = 0; f < got && fadeIn_ > 0; ++f, --fadeIn_) {
    const float gain = 1.0f - static_cast<float>(fadeIn_) / kConcealFrames;
    for (size_t ch = 0; ch < channels; ++ch) out[f * channels + ch] *= gain;
  }
  if (got > 0) {
    std::memcpy(last_.data(), out + (got - 1) * channels, channels * sizeof(float));
    gap_ = 0;
  }
  if (got < n) {
    for (size_t f = got; f < n; ++f) {
      gap_ = std::min(gap_ + 1, kConcealFrames);
      const float gain = 1.0f - static_cast<float>(gap_) / kConcealFrames;
      for (size_t ch = 0; ch < channels; ++ch) out[f * channels + ch] = last_[ch] * gain;
    }
    fadeIn_ = kConcealFrames;
    late_.fetch_add(n - got, std::memory_order_relaxed);
    lateChunks_.fetch_add(1, std::memory_order_relaxed);
    owed_ += static_cast<int64_t>(n - got);
  }
  sent_.fetch_add(n, std::memory_order_release);
  return input_.readAvailable() >= static_cast<size_t>(blockFrames_);
}

bool DspBlockQueue::takeBlock(float* in) {
  const auto block = static_cast<size_t>(blockFrames_);
  while (input_.readAvailable() >= block) {
    // Input frame i plays at output slot i + latency; a block whose last
    // slot has been sent is not worth computing. Dropped input took its
    // slots with it, so it counts towards where this block stands.
    const uint64_t sent = sent_.load(std::memory_order_acquire);
    const uint64_t position = taken_ + dropped_.load(std::memory_order_acquire);
    if (sent >= position + static_cast<uint64_t>(latencyFrames_) + block) {
      input_.skip(block);
      taken_ += block;
      skipped_.fetch_add(1, std::memory_order_relaxed);
      neverFrames_.fetch_add(block, std::memory_order_release);
      continue;
    }
    input_.read(bytes(in), block);
    taken_ += block;
    return true;
  }
  return false;
}

void DspBlockQueue::putBlock(const float* out) {
  output_.write(bytes(out), static_cast<size_t>(blockFrames_));
}

}  // namespace t3k::usb
