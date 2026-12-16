// ClockModel: the feedback endpoint's value (its formats, its unit, its
// plausible range) and the frames it asks for.

#include <cmath>

#include "ClockModel.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

// How far off nominal the model paces, in parts per million, read from the
// frames it asks for over a second of 1 ms URBs.
double pacedPpm(ClockModel& model) {
  long long total = 0;
  const int urbs = 100000;
  for (int i = 0; i < urbs; ++i) total += model.feedbackFrames(48);
  return (static_cast<double>(total) / (48.0 * urbs) - 1.0) * 1e6;
}

TEST(ClockModel, ParsesFeedbackFormats) {
  // UAC2 16.16, 4 bytes: 0x000C0000 = 12.0.
  const uint8_t raw16[4] = {0x00, 0x00, 0x0C, 0x00};
  EXPECT_DOUBLE_EQ(ClockModel::parseFeedback(raw16, 4), 12.0);
  // UAC1 10.14, 3 bytes: 48.0 = 48 * 16384 = 0x0C0000.
  const uint8_t raw14[3] = {0x00, 0x00, 0x0C};
  EXPECT_DOUBLE_EQ(ClockModel::parseFeedback(raw14, 3), 48.0);
}

TEST(ClockModel, PacesAtTheRateTheDeviceAsksFor) {
  ClockModel model;
  model.setFeedback(6.003, 6);  // +500 ppm at 48 kHz high speed
  EXPECT_TRUE(model.hasFeedback());

  // A 48-frame URB at +500 ppm is 48.024 frames on average: fractional
  // frames must carry across URBs, not round away.
  long long total = 0;
  const int n = 10000;
  for (int i = 0; i < n; ++i) total += model.feedbackFrames(48);
  EXPECT_NEAR(static_cast<double>(total) / n, 48.024, 0.01);

  ClockModel exact;
  exact.setFeedback(6.0, 6);
  for (int i = 0; i < 100; ++i) EXPECT_EQ(exact.feedbackFrames(48), 48);
}

TEST(ClockModel, RejectsImplausibleFeedback) {
  ClockModel model;
  model.setFeedback(0.0, 6);    // stalled endpoint
  EXPECT_FALSE(model.hasFeedback());
  model.setFeedback(6.0, 0);     // bad nominal
  EXPECT_FALSE(model.hasFeedback());
  model.setFeedback(6.0, 6);
  model.setFeedback(7.5, 6);     // garbled packet: the last good value stands
  EXPECT_NEAR(pacedPpm(model), 0.0, 1.0);
}

// Devices report in other units than the specification's: a value a power
// of two off the nominal is the same clock, read at that power.
TEST(ClockModel, FeedbackUnitIsLearnedFromTheFirstValue) {
  ClockModel model;
  model.setFeedback(48.024, 6);  // frames per millisecond, at high speed
  EXPECT_TRUE(model.hasFeedback());
  EXPECT_NEAR(pacedPpm(model), 500.0, 1.0);
  model.setFeedback(47.976, 6);
  EXPECT_NEAR(pacedPpm(model), -500.0, 1.0);

  ClockModel shifted;
  shifted.setFeedback(6.0 / 4.0, 6);  // a 16.16 value read as 10.14
  EXPECT_NEAR(pacedPpm(shifted), 0.0, 1.0);
}

TEST(ClockModel, ClearFeedbackForgetsTheValue) {
  ClockModel model;
  model.setFeedback(6.0 * (1.0 - 100e-6), 6);
  EXPECT_NEAR(pacedPpm(model), -100.0, 1.0);
  model.clearFeedback();
  EXPECT_FALSE(model.hasFeedback());
}

}  // namespace
}  // namespace t3k::usb
