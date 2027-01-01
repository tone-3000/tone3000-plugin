#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

// One processor, one audio-thread writer. The message thread starts, polls
// and cancels. Only aggregate levels cross threads. No audio is retained.
class GateLearn {
public:
  using Request = std::uint32_t;
  static constexpr int kWindows = 30;  // 3 s, independent of host block size
  enum class State { idle, listening, ready, noSignal, clipped, unstable, tooLoud, invalid };
  struct Result {
    State state = State::idle;
    int windows = 0;
    int floorDb = 0;
    int thresholdDb = 0;
  };

  Request start() noexcept {
    next_ += kStride;
    if (next_ == 0) next_ = kStride;
    status_.store(next_, std::memory_order_release);
    return next_;
  }

  // The host can restart audio while a suggestion is still on screen. Only
  // revoke the ticket here. The next capture resets its own audio-thread data.
  void invalidate() noexcept { status_.store(0, std::memory_order_release); }

  void cancel(Request id) noexcept {
    if (id != 0 && generation(status_.load(std::memory_order_relaxed)) == id)
      status_.store(0, std::memory_order_release);
  }

  Result poll(Request id) const noexcept {
    const auto status = status_.load(std::memory_order_acquire);
    if (id == 0 || generation(status) != id) return {};
    const auto count = static_cast<int>(status - id);
    if (count < kWindows) return {State::listening, count};
    // Published with the last window. The audio thread can't write again
    // until the message thread starts another measurement.
    if (failure_ != State::idle) return {failure_};
    auto levels = powers_;
    std::sort(levels.begin(), levels.end());
    // Nearest-rank 10th and 90th percentiles of the per-window powers.
    const double low = levels[kWindows / 10 - 1];
    const double floor = levels[kWindows * 9 / 10 - 1];
    // The Gate knob bottoms at -100 dB. Below -109 dBFS even the proposed
    // 9 dB margin would be outside that range. Reject dropouts as well.
    if (floor <= 0) return {State::noSignal};
    const double db = 10 * std::log10(floor);
    if (db < -109) return {State::noSignal};
    // Reject a roughly 6 dB central spread, 12 dB overall spread or a
    // single transient more than 18 dB above the floor.
    if (levels.front() <= 0 || floor > 4 * low ||
        levels.back() > 16 * levels.front() || peak_ * peak_ > 64 * floor)
      return {State::unstable};
    const int floorDb = static_cast<int>(std::round(db));
    if (floorDb > -35) return {State::tooLoud};
    // 5 dB of gate hysteresis plus 4 dB for crests above the RMS floor.
    return {State::ready, kWindows, floorDb, floorDb + 9};
  }

  // Audio thread, after channel selection, before input gain. Check raw and
  // post-gain peaks, measure the level that actually reaches the gate.
  void process(const float* left, const float* right, int frames, double sampleRate,
               float inputGain) noexcept {
    auto status = status_.load(std::memory_order_acquire);
    const auto id = generation(status);
    if (id == 0 || status - id == kWindows || frames <= 0) return;
    if (id != active_) {
      active_ = id;
      sampleRate_ = sampleRate;
      gain_ = inputGain;
      stereo_ = right != nullptr;
      peak_ = 0;
      window_ = {};
      failure_ = State::idle;
    }

    int count = static_cast<int>(status - id);
    if (left == nullptr || !(sampleRate >= 1000 && sampleRate <= 1000000) ||
        !std::isfinite(inputGain) || inputGain <= 0) {
      failure_ = State::invalid;
    } else if (sampleRate != sampleRate_ || inputGain != gain_ || (right != nullptr) != stereo_) {
      failure_ = State::unstable;
    } else {
      const auto length = static_cast<int>(sampleRate * 0.1 + 0.5);
      for (int i = 0; i < frames && count < kWindows; ++i) {
        const float l = left[i], r = right != nullptr ? right[i] : 0.0f;
        if (!std::isfinite(l) || !std::isfinite(r)) {
          failure_ = State::invalid;
          break;
        }
        const auto raw = std::max(std::abs(l), std::abs(r));
        if (raw >= 1.0f || raw * inputGain >= 1.0f) {
          failure_ = State::clipped;
          break;
        }
        window_.left.add(l * inputGain);
        window_.right.add(r * inputGain);
        if (++window_.size == length) {
          peak_ = std::max({peak_, window_.left.peak(length), window_.right.peak(length)});
          powers_[static_cast<std::size_t>(count++)] =
              std::max(window_.left.power(length), window_.right.power(length));
          window_ = {};
        }
      }
    }
    if (failure_ != State::idle) count = kWindows;
    const auto updated = id + static_cast<Request>(count);
    if (updated != status)
      status_.compare_exchange_strong(status, updated, std::memory_order_release,
                                      std::memory_order_relaxed);
  }

private:
  // One word publishes generation and progress together. A late callback
  // cannot resurrect a cancelled request or complete a newer one. A failed
  // compare/exchange needs no retry, as the UI has abandoned that capture.
  static constexpr Request kStride = 32;
  static_assert(kWindows < kStride && std::atomic<Request>::is_always_lock_free);
  static Request generation(Request status) noexcept { return status & ~(kStride - 1); }
  std::atomic<Request> status_{0};
  Request next_ = 0;  // message thread only

  struct Channel {
    double sum = 0, squares = 0;
    double minimum = 1, maximum = -1;
    void add(double x) noexcept {
      sum += x;
      squares += x * x;
      minimum = std::min(minimum, x);
      maximum = std::max(maximum, x);
    }
    double peak(int size) const noexcept {
      const double mean = sum / size;
      return std::max(maximum - mean, mean - minimum);
    }
    double power(int size) const noexcept {
      const double mean = sum / size;
      return squares / size - mean * mean;  // ignore a DC offset
    }
  };
  struct Window {
    Channel left, right;
    int size = 0;
  } window_;
  Request active_ = 0;
  double sampleRate_ = 0;
  float gain_ = 0;
  double peak_ = 0;
  bool stereo_ = false;
  State failure_ = State::idle;
  std::array<double, kWindows> powers_{};
};
