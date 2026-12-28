// Three seconds of host-rate input, before the Input control and gate.
// The message thread only arms/cancels and reads completed measurements.
// Each arm has a new ticket so an in-flight callback cannot publish a
// cancelled measurement as the next one.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
#include <optional>

class InputProbe {
public:
  struct Reading {
    float peak = 0;
    bool clipped = false;
    // Peak amplitude from the RMS of a verified, steady 1 kHz sine.
    // A reference must come from a single input, never a stereo sum.
    double sine = 0;
  };

  void prepare(double rate) {
    cancel();
    length_ = static_cast<int>(std::round(3.0 * rate));
    window_ = std::max(1, static_cast<int>(std::round(rate / 20.0)));
    coefficient_ = 2 * std::cos(2 * std::numbers::pi * 1000.0 / rate);
  }

  void start(bool reference) {
    ticket_ += 2;
    if (ticket_ == 0) ticket_ = 2;
    requested_.store(ticket_ | (reference ? 1u : 0u), std::memory_order_release);
  }
  void cancel() { requested_.store(0, std::memory_order_release); }
  bool active() const { return requested_.load(std::memory_order_relaxed) != 0; }

  std::optional<Reading> read() const {
    const auto request = requested_.load(std::memory_order_acquire);
    if (request == 0 || completed_.load(std::memory_order_acquire) != request)
      return {};
    // The writer cannot touch result_ again until start() on this thread.
    return result_;
  }

  // Audio thread only. Scan selected channels before the mono fold can
  // conceal a clipped sample. The estimate uses the effective source.
  void push(const float* first, const float* second, bool fold, int count) {
    const auto request = requested_.load(std::memory_order_acquire);
    if (request == 0 || request == completed_.load(std::memory_order_relaxed)) return;
    if (request != recording_) {
      recording_ = request;
      take_ = {};
      take_.checkSine = (request & 1u) != 0 && second == nullptr;
    }

    const int n = std::min(count, length_ - take_.frames);
    for (int i = 0; i < n; ++i) {
      const float a = first[i], b = second != nullptr ? second[i] : a;
      const float raw = std::max(std::abs(a), std::abs(b));
      // Include positive full scale of a signed 16-bit ADC.
      if (!std::isfinite(a) || !std::isfinite(b) || raw >= 32767.0f / 32768.0f) {
        take_.reading.clipped = true;
        break;
      }
      const float peak = fold ? std::abs(0.5f * (a + b)) : raw;
      take_.reading.peak = std::max(take_.reading.peak, peak);
      if (take_.checkSine) checkSample(a);
    }
    take_.frames += n;
    if (take_.frames < length_ && !take_.reading.clipped) return;
    // Rounding the window length can leave an unverified tail (e.g. at 22.05 kHz).
    const int verified = take_.frames - take_.samples;
    if (take_.checkSine && !take_.reading.clipped && verified > 0)
      take_.reading.sine = std::sqrt(2 * take_.sumSquares / verified);
    result_ = take_.reading;
    completed_.store(request, std::memory_order_release);
  }

private:
  // Goertzel at 1 kHz in 50 ms windows. Short windows tolerate clock
  // drift between the reference generator and the interface. Reject a
  // weak, impure or varying reference instead of guessing its level.
  void checkSample(double sample) {
    auto& t = take_;
    const double next = sample + coefficient_ * t.y1 - t.y2;
    t.y2 = t.y1;
    t.y1 = next;
    t.energy += sample * sample;
    if (++t.samples < window_) return;
    t.sumSquares += t.energy;
    const double tone = 2 * (t.y1 * t.y1 + t.y2 * t.y2 - coefficient_ * t.y1 * t.y2) / window_;
    if (t.firstEnergy == 0) t.firstEnergy = t.energy;
    t.checkSine = t.energy > 0.0000005 * window_ && tone >= 0.99 * t.energy &&
                  std::abs(t.energy - t.firstEnergy) <= 0.05 * t.firstEnergy;
    t.samples = 0;
    t.energy = t.y1 = t.y2 = 0;
  }

  static_assert(std::atomic<unsigned>::is_always_lock_free);
  std::atomic<unsigned> requested_{0}, completed_{0};
  unsigned ticket_ = 0, recording_ = 0;
  Reading result_;
  int length_ = 0, window_ = 0;
  double coefficient_ = 0;
  struct Take {
    Reading reading;
    int frames = 0, samples = 0;
    bool checkSine = false;
    double sumSquares = 0, energy = 0, firstEnergy = 0, y1 = 0, y2 = 0;
  } take_;
};
