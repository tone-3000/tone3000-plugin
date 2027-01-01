#include "ClockModel.h"

#include <algorithm>
#include <cmath>

namespace t3k::usb {
namespace {

// The device rate may legitimately wander a few hundred ppm, and a cold
// start can read a little worse, but a feedback value outside this band is
// a garbled packet, not a clock.
constexpr double kMinFeedbackRatio = 0.875;
constexpr double kMaxFeedbackRatio = 1.125;

}  // namespace

void ClockModel::setFeedback(double value, double nominal) {
  if (!(nominal > 0.0) || !(value > 0.0)) return;
  if (feedbackScale_ == 0.0) {
    double scale = 1.0;
    for (int i = 0; i < 32 && value * scale < nominal * 0.75; ++i) scale *= 2.0;
    for (int i = 0; i < 32 && value * scale > nominal * 1.5; ++i) scale *= 0.5;
    feedbackScale_ = scale;
  }
  const double ratio = value * feedbackScale_ / nominal;
  if (ratio < kMinFeedbackRatio || ratio > kMaxFeedbackRatio) {
    feedbackScale_ = 0.0;
    return;
  }
  feedbackValid_ = true;
  feedbackRatio_ = ratio;
}

void ClockModel::clearFeedback() {
  feedbackValid_ = false;
  feedbackRatio_ = 1.0;
  feedbackRemainder_ = 0.0;
}

void ClockModel::reset() {
  feedbackScale_ = 0.0;
  clearFeedback();
}

int ClockModel::feedbackFrames(int nominalFrames) {
  // Exactly what the device asked for, and nothing on the capture ring's
  // fill: the device steers its own playback FIFO with this value, so a
  // host that trims as well fights it (every frame added comes back as a
  // lower request, and the trims never stop).
  feedbackRemainder_ += static_cast<double>(nominalFrames) * feedbackRatio_;
  const double whole = std::floor(feedbackRemainder_);
  feedbackRemainder_ -= whole;
  return std::max(1, static_cast<int>(whole));
}

double ClockModel::parseFeedback(const uint8_t* data, size_t bytes) {
  uint32_t raw = 0;
  if (bytes >= 4) {
    raw = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
          (static_cast<uint32_t>(data[2]) << 16) |
          (static_cast<uint32_t>(data[3]) << 24);
    return static_cast<double>(raw) / 65536.0;
  }
  raw = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
        (static_cast<uint32_t>(data[2]) << 16);
  return static_cast<double>(raw) / 16384.0;
}

}  // namespace t3k::usb
