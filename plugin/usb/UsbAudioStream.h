#pragma once

// The isochronous stream: the URB pools for both directions, the capture
// ring between them, playback pacing and the xrun bookkeeping. It talks to
// the outside only through an UrbTransport (usbfs on Android) and a
// Callback, so the whole machine runs on the host against a scripted
// transport: every ordering, xrun and teardown case is tested without
// hardware.
//
// Each direction keeps N URBs queued, each a whole number of milliseconds
// of packets at its endpoint's cadence. One thread pumps: it reaps a
// completed URB, handles it and submits it again.
//
//   - A capture URB's packets go into the capture ring (the actual length
//     of each decides; a packet may run a frame over or under nominal).
//   - A playback URB is refilled before it is submitted again: the callback
//     gets the ring's input and writes the output straight into the URB.
//   - A period lost on the wire shows in the two directions' completed URB
//     counts (checkUrbLead); usbfs reports no frame numbers to tell it by.
//   - stop() discards what is queued and reaps it back. Returning the
//     device to altsetting 0 is the control path's job.
//
// How many frames a playback URB carries is the pacing:
//
//   - With an explicit feedback endpoint, what the device asks for, and the
//     capture ring is held on target from its own side (correctCapture).
//   - Without one (implicit feedback, adaptive endpoints), as many frames
//     as capture delivered: both run on the device's one clock.
//   - On a synchronous endpoint, exactly the nominal count.
//
// In every mode the capture ring is held on its target from the capture
// side (correctCapture).

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "AudioRing.h"
#include "ClockModel.h"
#include "UsbAudioTypes.h"

namespace t3k::usb {

/** One isochronous URB: a buffer plus per-packet descriptors. Mirrors
    usbdevfs_urb but stays portable; the transport maps it. */
struct Urb {
  uint8_t endpoint = 0;
  std::vector<uint8_t> buffer;
  /** Per-packet requested and actual lengths, and status (0 or -errno). */
  std::vector<uint32_t> packetLengths;
  std::vector<uint32_t> packetActual;
  std::vector<int32_t> packetStatus;
  int status = 0;  // URB-level status (0 or -errno)
  bool inFlight = false;
  bool isCapture = true;
  /** Capture URBs on the explicit feedback endpoint: IN direction, but the
      payload is a rate value, not audio, and it never touches the ring. */
  bool isFeedback = false;
};

class UrbTransport {
 public:
  virtual ~UrbTransport() = default;
  /** Submit for async completion. False = rejected (device gone). */
  virtual bool submit(Urb* urb) = 0;
  /** Block up to timeoutMs for a completed URB; nullptr on timeout. */
  virtual Urb* reap(int timeoutMs) = 0;
  /** Ask the kernel to cancel an in-flight URB (it will still be reaped). */
  virtual void discard(Urb* urb) = 0;
  /** True once the transport has seen a fatal error (device unplugged:
      reap fails instead of returning URBs). The stream goes quiescent
      instead of counting xruns forever. */
  virtual bool deviceGone() const { return false; }
};

class UsbAudioStream {
 public:
  struct Callback {
    virtual ~Callback() = default;
    /** Run on the pump thread once per playback URB. in is frames *
        inChannels and out frames * outChannels interleaved floats, laid out
        as the capture and playback wire formats. frames varies by one
        around callbackFrames(). Input that never arrived repeats the last
        frame; out starts as silence. */
    virtual void process(const float* in, int inChannels, float* out, int outChannels,
                         int frames) = 0;
  };

  struct Options {
    /** URBs kept queued per endpoint. */
    int urbsInFlight = 3;
    /** Length of one URB in milliseconds. */
    int urbMs = 1;
    size_t ringFrames = 512;
    /** The capture ring fill pacing aims for; 0 means half the ring. */
    size_t ringTargetFrames = 0;
    /** Bounded retry for a rejected submit(). A transient usbfs failure
        must not tear the stream down; only deviceGone() is fatal.
        Attempts includes the first try; the backoff is per retry and 0 in
        tests so the host suite stays instant. */
    int submitAttempts = 3;
    int submitBackoffMicros = 250;
    /** Monotonic nanoseconds, for telling a feedback value that has gone
        stale and a pump that was away longer than the queued URBs last.
        Null leaves both checks out. */
    std::function<uint64_t()> nowNs;
  };

  UsbAudioStream(const StreamConfig& config, const Options& options,
                 UrbTransport& transport, Callback& callback);

  /** Submit the first round of URBs. */
  bool start();
  /** Discard outstanding URBs, reap them back and go quiescent. */
  void stop();

  /** Handle one reap. False = nothing completed within timeoutMs. */
  bool pumpOnce(int timeoutMs);

  bool running() const { return running_; }
  /** The capture ring has been aligned after start(): from here on, what
      the counters count is a break in running audio. */
  bool settled() const { return urbsSinceStart_ < 0; }
  /** Frames the callback sees per invocation at the nominal pacing. */
  int callbackFrames() const;
  const StreamStats& captureStats() const { return captureStats_; }
  const StreamStats& playbackStats() const { return playbackStats_; }
  const StreamStats& feedbackStats() const { return feedbackStats_; }
  /** Start the capture ring's fill range (StreamStats) afresh. */
  void resetFillRange() {
    playbackStats_.ringFillMin = SIZE_MAX;
    playbackStats_.ringFillMax = 0;
  }
  ClockModel& clock() { return clock_; }

  int inFlightCount() const;

  static void stretchForTest(float* data, int channels, int from, int to) {
    stretch(data, channels, from, to);
  }

  /** Test hook: cancel one in-flight URB so the next reap takes the error
      path exactly as a device-side error burst would. The
      kernel reaps it with -ECONNRESET; the machine counts the xrun and
      resubmits. Returns the number of URBs cancelled (0 or 1). */
  int discardOneInFlight();

 private:
  void prepareCaptureUrb(Urb& urb);
  void preparePlaybackUrb(Urb& urb);
  void prepareFeedbackUrb(Urb& urb);
  void handleCapture(Urb& urb);
  void handlePlayback(Urb& urb);
  void handleFeedback(Urb& urb);
  bool resubmit(Urb& urb);
  /** Bounded submit retry; false only after exhausting attempts or when the
      transport has seen a fatal device error. */
  bool submitWithRetry(Urb& urb, StreamStats& stats);
  /** Retry URBs whose deferred submission failed a previous round. */
  bool drainRetryQueue();
  void noteXrun(StreamStats& stats) { ++stats.xruns; }
  /** Frames for the next playback URB (see the pacing notes above). */
  int paceFrames();
  /** After each playback URB: tell a lost service period from the two
      directions' completed URB counts (see the definition). */
  void checkUrbLead();
  /** How this URB reads the capture ring: frames to drop first, frames of
      it to hold (repeat), or one frame more or less, stretched to fit. */
  struct CaptureCorrection {
    size_t skip = 0;
    size_t hold = 0;
    int slip = 0;
  };
  /** Pacing leaves the capture ring to itself: it stays wherever the start
      left it, a disruption moves it, and a device's capture can run a
      little off what it asks to play. This keeps the ring on target from
      the capture side: a slip of one frame every so often for drift, and
      one step back after a disruption (or to align the start). */
  CaptureCorrection correctCapture(size_t fill, int frames);
  /** Resample interleaved frames from one count to another, in place. */
  static void stretch(float* data, int channels, int from, int to);

  StreamConfig config_;
  Options options_;
  UrbTransport& transport_;
  Callback& callback_;
  ClockModel clock_;
  // Each direction's packets per URB and nominal frames per packet.
  int playbackPackets_;
  int playbackFramesPerPacket_;
  int capturePackets_;
  int captureFramesPerPacket_;
  int playbackBytesPerFrame_;
  int captureBytesPerFrame_;
  size_t targetFill_;
  // Frames capture has delivered over nominal that playback has yet to
  // follow (pacing without a feedback endpoint).
  int captureSurplus_ = 0;
  double fillAverage_ = 0.0;
  bool fillAveraged_ = false;
  int urbsSinceStart_ = 0;  // playback URBs, until the first alignment
  int urbsSinceSlip_ = 0;

  std::vector<std::unique_ptr<Urb>> urbs_;
  /** URBs whose submit failed transiently; retried on the next pump before
      blocking in reap. They are not in flight and hold no kernel resources. */
  std::vector<Urb*> retryQueue_;
  std::vector<Urb*> retryScratch_;
  AudioRing captureRing_;
  std::vector<float> inScratch_;
  std::vector<uint8_t> wireScratch_;
  std::vector<float> outScratch_;

  StreamStats captureStats_;
  StreamStats playbackStats_;
  StreamStats feedbackStats_;
  bool running_ = false;
  uint64_t lastFeedbackNs_ = 0;
  uint64_t lastPumpNs_ = 0;
  // Captured minus played URBs: its range since the last miss, and the
  // reaps left before the range is trusted.
  int64_t leadMin_ = 0;
  int64_t leadMax_ = 0;
  int leadWarmup_ = 0;
};

}  // namespace t3k::usb
