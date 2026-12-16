#pragma once

// The device's explicit feedback, turned into playback pacing. An
// asynchronous interface runs on its own clock, up to a few hundred ppm off
// the host's, and says on its feedback endpoint how many frames it wants.
// This reads that value and turns it into whole frames per playback URB.

#include <cstddef>
#include <cstdint>

namespace t3k::usb {

class ClockModel {
 public:
  /** Feed one explicit-feedback value against its nominal: frames per
      microframe at high speed, per frame at full speed. Devices differ in
      the value's fixed-point format and unit, always by a power of two, so
      the first value fixes the power that maps it onto the nominal (as
      Linux's snd-usb-audio does) and later values use it. A value still
      more than an eighth off after that is a garbled packet and is ignored;
      the power is then learned afresh. */
  void setFeedback(double value, double nominal);
  /** Forget the value (the feedback endpoint stopped). */
  void clearFeedback();
  bool hasFeedback() const { return feedbackValid_; }
  /** Forget the value and its unit, as for a new stream. */
  void reset();

  /** Frames for the next playback URB of nominalFrames, at the rate the
      device last asked for: the fraction of a frame left over carries to
      the next call. Only meaningful while hasFeedback(). */
  int feedbackFrames(int nominalFrames);

  /** Read an explicit feedback packet by its length: 4 bytes are 16.16,
      3 bytes 10.14. */
  static double parseFeedback(const uint8_t* data, size_t bytes);

 private:
  bool feedbackValid_ = false;
  /** Reported rate over nominal rate. */
  double feedbackRatio_ = 1.0;
  /** The power of two that maps the device's values onto the nominal
      (0 = not learned yet). */
  double feedbackScale_ = 0.0;
  /** Fraction of a frame carried between URBs. */
  double feedbackRemainder_ = 0.0;
};

}  // namespace t3k::usb
