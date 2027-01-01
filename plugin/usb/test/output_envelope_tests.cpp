// OutputEnvelope: silent start, ramp in, ramp out on stop.

#include <vector>

#include "OutputEnvelope.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

TEST(OutputEnvelope, HoldsSilenceThenRampsIn) {
  OutputEnvelope envelope;
  envelope.start(100, 50);
  std::vector<float> frames(2 * 300, 1.0f);  // stereo
  envelope.apply(frames.data(), 300, 2);
  for (int f = 0; f < 100; ++f) ASSERT_EQ(frames[static_cast<size_t>(2 * f)], 0.0f);
  for (int f = 100; f < 150; ++f) {
    const float gain = frames[static_cast<size_t>(2 * f)];
    ASSERT_NEAR(gain, (f - 99) / 50.0f, 1e-5f);
    ASSERT_EQ(frames[static_cast<size_t>(2 * f + 1)], gain);
  }
  for (int f = 150; f < 300; ++f) ASSERT_EQ(frames[static_cast<size_t>(2 * f)], 1.0f);
  EXPECT_FALSE(envelope.silent());
}

TEST(OutputEnvelope, FadesOutThenStaysSilent) {
  OutputEnvelope envelope;
  envelope.start(0, 40);
  std::vector<float> frames(100, 1.0f);
  envelope.apply(frames.data(), 100, 1);
  envelope.fadeOut();
  std::fill(frames.begin(), frames.end(), 1.0f);
  envelope.apply(frames.data(), 20, 1);
  EXPECT_FALSE(envelope.silent());
  EXPECT_NEAR(frames[19], 0.5f, 1e-5f);
  envelope.apply(frames.data() + 20, 80, 1);
  EXPECT_TRUE(envelope.silent());
  for (size_t f = 39; f < frames.size(); ++f) ASSERT_EQ(frames[f], 0.0f);
}

TEST(OutputEnvelope, IsSilentUntilStarted) {
  OutputEnvelope envelope;
  EXPECT_TRUE(envelope.silent());
  envelope.start(10, 10);
  EXPECT_FALSE(envelope.silent());
}

}  // namespace
}  // namespace t3k::usb
