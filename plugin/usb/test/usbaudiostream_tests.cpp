// The stream against a scripted transport: submission order, pacing, xrun
// accounting, unplug and teardown.

#include <algorithm>
#include <cstdint>
#include <vector>

#include "PcmConvert.h"
#include "UsbAudioStream.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

// How far off nominal the stream's clock paces playback, in parts per
// million, read from the frames it asks for.
double pacedPpm(ClockModel& clock) {
  long long total = 0;
  const int urbs = 100000;
  for (int i = 0; i < urbs; ++i) total += clock.feedbackFrames(48);
  return (static_cast<double>(total) / (48.0 * urbs) - 1.0) * 1e6;
}

constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr int kSubslot = 3;
constexpr int kBpf = kChannels * kSubslot;  // 6 bytes per frame

StreamConfig testConfig() {
  StreamConfig cfg;
  cfg.sampleRate = kRate;
  cfg.playback = {kChannels, kSubslot, 24};
  cfg.capture = {kChannels, kSubslot, 24};
  cfg.speed = UsbSpeed::high;
  cfg.playbackPacketsPerMs = 8;
  cfg.capturePacketsPerMs = 8;
  cfg.playbackEndpoint = 0x02;
  cfg.captureEndpoint = 0x81;
  return cfg;
}

struct FakeTransport : UrbTransport {
  std::vector<Urb*> inFlight;
  std::vector<Urb*> completed;
  int discards = 0;
  bool rejectSubmits = false;
  bool rejectFeedbackSubmits = false;
  bool rejectPlaybackSubmits = false;
  bool gone = false;
  /** Fail this many submit() calls, then accept again (transient error). */
  int failNextSubmits = 0;

  bool deviceGone() const override { return gone; }

  bool submit(Urb* urb) override {
    if (failNextSubmits > 0) {
      --failNextSubmits;
      return false;
    }
    if (rejectSubmits) return false;
    if (rejectPlaybackSubmits && !urb->isCapture) return false;
    if (rejectFeedbackSubmits && urb->isFeedback) return false;
    inFlight.push_back(urb);
    return true;
  }
  Urb* reap(int) override {
    if (completed.empty()) return nullptr;
    Urb* urb = completed.front();
    completed.erase(completed.begin());
    return urb;
  }
  void discard(Urb* urb) override {
    ++discards;
    // The kernel reaps discarded URBs with -ECONNRESET; mirror that.
    urb->status = -104;
    completed.push_back(urb);
    for (size_t i = 0; i < inFlight.size(); ++i) {
      if (inFlight[i] == urb) {
        inFlight.erase(inFlight.begin() + static_cast<long>(i));
        break;
      }
    }
  }
  /** Mark every packet as arriving full and error-free. */
  static void fillFull(Urb* urb) {
    for (size_t p = 0; p < urb->packetLengths.size(); ++p) {
      urb->packetActual[p] = urb->packetLengths[p];
      urb->packetStatus[p] = 0;
    }
    urb->status = 0;
  }
  /** Hand a completed URB to the stream; packet fields are the caller's. */
  void complete(Urb* urb) {
    for (size_t i = 0; i < inFlight.size(); ++i) {
      if (inFlight[i] == urb) {
        inFlight.erase(inFlight.begin() + static_cast<long>(i));
        break;
      }
    }
    completed.push_back(urb);
  }
};

struct RecordingCallback : UsbAudioStream::Callback {
  int frames = 0;
  int inChannels = 0;
  int outChannels = 0;
  int calls = 0;
  std::vector<float> lastIn;
  float outValue = 0.25f;
  void process(const float* in, int inCh, float* out, int outCh, int f) override {
    frames = f;
    inChannels = inCh;
    outChannels = outCh;
    ++calls;
    lastIn.assign(in, in + static_cast<size_t>(f) * inCh);
    for (int i = 0; i < f * outCh; ++i) out[i] = outValue;
  }
};

Urb* firstOf(FakeTransport& t, bool capture) {
  for (Urb* u : t.inFlight) {
    if (u->isCapture == capture) return u;
  }
  return nullptr;
}

Urb* firstFeedback(FakeTransport& t) {
  for (Urb* u : t.inFlight) {
    if (u->isFeedback) return u;
  }
  return nullptr;
}

StreamConfig feedbackConfig() {
  StreamConfig cfg = testConfig();
  cfg.feedbackEndpoint = 0x82;
  cfg.feedbackBytes = 4;
  return cfg;
}

TEST(UsbAudioStream, StartSubmitsBothDirections) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(transport.inFlight.size(), 6u);  // 3 capture + 3 playback
  EXPECT_EQ(stream.inFlightCount(), 6);
  EXPECT_EQ(stream.callbackFrames(), 48);  // 8 packets * 6 frames at 48 kHz HS
}

TEST(UsbAudioStream, CaptureReapFillsRingAndResubmits) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());

  Urb* urb = firstOf(transport, /*capture=*/true);
  ASSERT_NE(urb, nullptr);
  // Packets full of a recognizable wire pattern (frame n = value n).
  for (int p = 0; p < 8; ++p) {
    for (int f = 0; f < 6; ++f) {
      const int32_t v = p * 6 + f;
      uint8_t* at = urb->buffer.data() + (p * 7 + f) * kBpf;  // 7-frame packets
      at[0] = static_cast<uint8_t>(v & 0xff);
      at[1] = static_cast<uint8_t>((v >> 8) & 0xff);
      at[2] = static_cast<uint8_t>((v >> 16) & 0xff);
      at[3] = 0;
      at[4] = 0;
      at[5] = 0;
    }
    urb->packetActual[p] = urb->packetLengths[p];  // full packet (7 frames)
    urb->packetStatus[p] = 0;
  }
  transport.complete(urb);

  ASSERT_TRUE(stream.pumpOnce(0));
  // 8 packets * 7 frames arrived; nominal is 6, so the tolerance check must
  // accept this without an xrun.
  EXPECT_EQ(stream.captureStats().urbsReaped, 1u);
  EXPECT_EQ(stream.captureStats().xruns, 0u);
  EXPECT_EQ(transport.inFlight.size(), 6u);  // resubmitted
}

TEST(UsbAudioStream, PlaybackReapRunsCallbackAndFillsWire) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());

  // start() primes every playback URB through the callback (the URBs must
  // leave the door with data), so the reap is one call past the priming.
  const int primed = cb.calls;
  EXPECT_EQ(primed, 3);

  Urb* urb = firstOf(transport, /*capture=*/false);
  ASSERT_NE(urb, nullptr);
  FakeTransport::fillFull(urb);
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(cb.calls, primed + 1);
  EXPECT_EQ(cb.inChannels, kChannels);
  EXPECT_EQ(cb.outChannels, kChannels);

  // The URB buffer must be the callback's output on the wire.
  const int frames = cb.frames;
  std::vector<float> back(static_cast<size_t>(frames) * kChannels);
  pcm::wireToFloat(urb->buffer.data(), back.data(), static_cast<size_t>(frames),
                   kChannels, kSubslot);
  for (float v : back) EXPECT_NEAR(v, cb.outValue, 1e-4);
  EXPECT_EQ(stream.playbackStats().urbsReaped, 1u);
}

TEST(UsbAudioStream, DuplexCallbackSeesCapturedAudio) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream::Options options;
  options.ringTargetFrames = 48;
  UsbAudioStream stream(testConfig(), options, transport, cb);
  ASSERT_TRUE(stream.start());

  // Capture first: 8 packets x 6 frames of a ramp in the left channel, each
  // packet at the start of its 7-frame slot in the URB.
  Urb* cap = firstOf(transport, /*capture=*/true);
  ASSERT_NE(cap, nullptr);
  for (int p = 0; p < 8; ++p) {
    for (int f = 0; f < 6; ++f) {
      const int32_t v = (p * 6 + f) << 12;
      uint8_t* at = cap->buffer.data() + (p * 7 + f) * kBpf;
      at[0] = static_cast<uint8_t>(v & 0xff);
      at[1] = static_cast<uint8_t>((v >> 8) & 0xff);
      at[2] = static_cast<uint8_t>((v >> 16) & 0xff);
    }
    cap->packetActual[p] = 6 * kBpf;
    cap->packetStatus[p] = 0;
  }
  transport.complete(cap);
  ASSERT_TRUE(stream.pumpOnce(0));

  // Then a playback reap: the callback must see those samples as input.
  Urb* play = firstOf(transport, /*capture=*/false);
  ASSERT_NE(play, nullptr);
  FakeTransport::fillFull(play);
  transport.complete(play);
  const int primed = cb.calls;
  ASSERT_TRUE(stream.pumpOnce(0));
  ASSERT_EQ(cb.calls, primed + 1);
  ASSERT_EQ(cb.frames, 48);
  ASSERT_EQ(cb.lastIn.size(), static_cast<size_t>(48) * kChannels);
  for (int f = 0; f < 48; ++f) {
    EXPECT_FLOAT_EQ(cb.lastIn[static_cast<size_t>(f) * kChannels], pcm::int24ToFloat(f << 12))
        << "frame " << f;
    EXPECT_FLOAT_EQ(cb.lastIn[static_cast<size_t>(f) * kChannels + 1], 0.0f);
  }
}

// The Polar Go's shape: 4 channels in, 2 out, both packed 24-bit. Each
// direction sizes its packets and its side of the callback from its own
// format.
TEST(UsbAudioStream, InputAndOutputFormatsAreIndependent) {
  StreamConfig cfg = testConfig();
  cfg.capture = {4, 3, 24};
  cfg.playback = {2, 3, 24};
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(cfg, {}, transport, cb);
  ASSERT_TRUE(stream.start());

  Urb* cap = firstOf(transport, /*capture=*/true);
  ASSERT_NE(cap, nullptr);
  // Capture packets hold up to 7 frames of 4 x 3 bytes.
  for (uint32_t len : cap->packetLengths) EXPECT_EQ(len, 7u * 12u);

  // Channel 3 (the third input) carries a marker; the others are silent.
  constexpr int kCapBpf = 12;
  for (int p = 0; p < 8; ++p) {
    for (int f = 0; f < 6; ++f) {
      uint8_t* at = cap->buffer.data() + (p * 7 + f) * kCapBpf;
      std::fill(at, at + kCapBpf, 0);
      at[2 * 3 + 2] = 0x40;  // +0.5 in packed 24-bit LE
    }
    cap->packetActual[p] = 6u * kCapBpf;
    cap->packetStatus[p] = 0;
  }
  transport.complete(cap);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 0u);

  Urb* play = firstOf(transport, /*capture=*/false);
  ASSERT_NE(play, nullptr);
  FakeTransport::fillFull(play);
  transport.complete(play);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(cb.inChannels, 4);
  EXPECT_EQ(cb.outChannels, 2);
  ASSERT_EQ(cb.lastIn.size(), static_cast<size_t>(cb.frames) * 4);
  for (int f = 0; f < cb.frames; ++f) {
    EXPECT_FLOAT_EQ(cb.lastIn[static_cast<size_t>(f) * 4 + 2], 0.5f);
    EXPECT_FLOAT_EQ(cb.lastIn[static_cast<size_t>(f) * 4 + 0], 0.0f);
  }
  // Playback packets carry 6 frames of 2 x 3 bytes.
  size_t total = 0;
  for (uint32_t len : play->packetLengths) total += len;
  EXPECT_EQ(total, static_cast<size_t>(cb.frames) * 6);
}

TEST(UsbAudioStream, SynchronousPlaybackIgnoresRingFill) {
  // Capture runs a frame over in every packet, but a synchronous endpoint
  // follows the USB frame clock: every playback URB stays at the nominal 48
  // frames.
  StreamConfig cfg = testConfig();
  cfg.playbackSynchronous = true;
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(cfg, {}, transport, cb);
  ASSERT_TRUE(stream.start());

  for (int i = 0; i < 8; ++i) {
    Urb* cap = firstOf(transport, /*capture=*/true);
    ASSERT_NE(cap, nullptr);
    FakeTransport::fillFull(cap);
    transport.complete(cap);
    ASSERT_TRUE(stream.pumpOnce(0));
  }

  Urb* play = firstOf(transport, /*capture=*/false);
  ASSERT_NE(play, nullptr);
  FakeTransport::fillFull(play);
  transport.complete(play);
  ASSERT_TRUE(stream.pumpOnce(0));

  EXPECT_EQ(cb.frames, 48);
  for (uint32_t len : play->packetLengths) EXPECT_EQ(len, static_cast<uint32_t>(6 * kBpf));
}

TEST(UsbAudioStream, RingPolicyCountersAreSurfaced) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  // The playback URBs primed before any capture count as underruns.
  const uint64_t startUnderruns = stream.playbackStats().ringUnderruns;

  // Overfill the ring: 12 x 48 frames into a 512-frame ring.
  for (int i = 0; i < 12; ++i) {
    Urb* cap = firstOf(transport, /*capture=*/true);
    ASSERT_NE(cap, nullptr);
    FakeTransport::fillFull(cap);
    transport.complete(cap);
    ASSERT_TRUE(stream.pumpOnce(0));
  }
  // A playback reap finds the lap, counting the overrun. The ring had data,
  // so no output underrun is added.
  Urb* play = firstOf(transport, /*capture=*/false);
  ASSERT_NE(play, nullptr);
  FakeTransport::fillFull(play);
  transport.complete(play);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.playbackStats().ringUnderruns, startUnderruns);

  // The overrun is visible on the capture stats after the next capture reap.
  Urb* cap = firstOf(transport, /*capture=*/true);
  ASSERT_NE(cap, nullptr);
  FakeTransport::fillFull(cap);
  transport.complete(cap);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().ringOverruns, 1u);
}


TEST(UsbAudioStream, ShortCapturePacketCountsXrun) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* urb = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(urb);
  urb->packetActual[0] = 4 * kBpf;  // 4 frames: 2 short of nominal 6
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 1u);
}

TEST(UsbAudioStream, PacketStatusErrorCountsXrun) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* urb = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(urb);
  urb->packetStatus[3] = -71;  // -EPROTO
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 1u);
}

TEST(UsbAudioStream, UnplugStopsResubmission) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* urb = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(urb);
  urb->status = -108;  // -ESHUTDOWN
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_FALSE(stream.running());
  EXPECT_EQ(transport.inFlight.size(), 5u);  // nothing resubmitted
}

TEST(UsbAudioStream, StopDiscardsAndCollectsEverything) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  stream.stop();
  EXPECT_EQ(transport.discards, 6);
  EXPECT_EQ(stream.inFlightCount(), 0);  // all reaped back
  EXPECT_FALSE(stream.running());
}

TEST(UsbAudioStream, TransportErrorQuiescesInsteadOfXrunning) {
  // Unplug mid-stream: reap reports a fatal error (no URB comes back). The
  // machine must go quiescent, not count a late reap every timeout.
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  transport.gone = true;
  EXPECT_FALSE(stream.pumpOnce(0));
  EXPECT_FALSE(stream.running());
  EXPECT_EQ(stream.captureStats().xruns, 0u);
  // Further pumps stay quiet too.
  EXPECT_FALSE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 0u);
}

TEST(UsbAudioStream, LateReapTimeoutCountsXrun) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_FALSE(stream.pumpOnce(50));  // nothing completed in time
  EXPECT_EQ(stream.captureStats().xruns, 1u);
}

TEST(UsbAudioStream, NonBlockingProbeDoesNotCountXrun) {
  // pumpOnce(0) is the drain loop's probe: no completion is normal, not a
  // late reap.
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_FALSE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 0u);
}

TEST(UsbAudioStream, StartsFeedbackUrbsWhenExplicitEndpointExists) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(feedbackConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_EQ(transport.inFlight.size(), 9u);  // 3 capture + 3 playback + 3 feedback
  Urb* fb = firstFeedback(transport);
  ASSERT_NE(fb, nullptr);
  EXPECT_EQ(fb->endpoint, 0x82);
  EXPECT_EQ(fb->packetLengths.size(), 8u);
  for (uint32_t len : fb->packetLengths) EXPECT_EQ(len, 4u);
}

TEST(UsbAudioStream, FeedbackReapDrivesTheClock) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(feedbackConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());

  Urb* fb = firstFeedback(transport);
  ASSERT_NE(fb, nullptr);
  // 6.003 frames per microframe in 16.16 = +501 ppm at 48 kHz high speed.
  const uint32_t raw = 393413;
  for (int p = 0; p < 8; ++p) {
    uint8_t* at = fb->buffer.data() + static_cast<size_t>(p) * 4;
    at[0] = static_cast<uint8_t>(raw & 0xff);
    at[1] = static_cast<uint8_t>((raw >> 8) & 0xff);
    at[2] = static_cast<uint8_t>((raw >> 16) & 0xff);
    at[3] = static_cast<uint8_t>((raw >> 24) & 0xff);
    fb->packetActual[p] = 4;
    fb->packetStatus[p] = 0;
  }
  transport.complete(fb);
  ASSERT_TRUE(stream.pumpOnce(0));

  EXPECT_TRUE(stream.clock().hasFeedback());
  EXPECT_EQ(stream.feedbackStats().feedbackErrors, 0u);
  EXPECT_NEAR(pacedPpm(stream.clock()), 501.0, 1.0);
  // The reaped feedback URB went back out.
  EXPECT_EQ(transport.inFlight.size(), 9u);
}

// Drives a feedback stream with 48-frame URBs whose capture packets carry
// the nominal 6 frames, as the device sends them.
struct FeedbackRig {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream;

  explicit FeedbackRig(size_t target, bool feedback = true)
      : stream(feedback ? feedbackConfig() : testConfig(), options(target), transport, cb) {
    EXPECT_TRUE(stream.start());
    if (feedback) stream.clock().setFeedback(6.0, 6);
  }
  static UsbAudioStream::Options options(size_t target) {
    UsbAudioStream::Options o;
    o.ringFrames = 256;
    o.ringTargetFrames = target;
    o.urbsInFlight = 5;
    return o;
  }
  void complete(bool capture, int extraFrames = 0) {
    Urb* urb = nullptr;
    for (Urb* u : transport.inFlight)
      if (u->isCapture == capture && !u->isFeedback) {
        urb = u;
        break;
      }
    ASSERT_NE(urb, nullptr);
    FakeTransport::fillFull(urb);
    if (capture) {  // allocated a frame long; the device sends 6
      const auto bpf = static_cast<uint32_t>(feedbackConfig().capture.bytesPerFrame());
      for (auto& actual : urb->packetActual) actual -= bpf;
      for (int p = 0; p < extraFrames; ++p) urb->packetActual[static_cast<size_t>(p)] += bpf;
    }
    transport.complete(urb);
    ASSERT_TRUE(stream.pumpOnce(0));
  }
  void steady(int urbs) {
    for (int i = 0; i < urbs; ++i) {
      complete(true);
      complete(false);
    }
  }
};

// A playback URB that goes out a period late (and every one after it) is a
// lost period: capture completes a URB more than playback. Order swings
// between the two are not misses.
TEST(UsbAudioStream, ALostPlaybackPeriodIsAnXrun) {
  FeedbackRig rig(96);
  rig.steady(100);
  for (int i = 0; i < 50; ++i) {  // completion order swings
    rig.complete(false);
    rig.complete(true);
  }
  EXPECT_EQ(rig.stream.playbackStats().slotMisses, 0u);
  const uint64_t xruns = rig.stream.playbackStats().xruns;
  rig.complete(true);  // playback's period is lost on the wire
  rig.steady(100);
  EXPECT_EQ(rig.stream.playbackStats().slotMisses, 1u);
  EXPECT_EQ(rig.stream.playbackStats().xruns, xruns + 1);
  EXPECT_EQ(rig.stream.captureStats().slotMisses, 0u);
}

// Pacing never trims on the capture ring, so a backlog that leaves it out
// of band (here: three capture URBs with no playback to match) is stepped
// back once the average fill confirms it, and single-frame slips take the
// rest; no input is lost to an overrun.
TEST(UsbAudioStream, RecentresARingOutOfBand) {
  FeedbackRig rig(64);
  rig.steady(100);
  for (int i = 0; i < 3; ++i) rig.complete(true);  // 144 frames more waiting
  rig.steady(64);
  EXPECT_EQ(rig.stream.playbackStats().ringRecentres, 0u);  // not on a swing
  rig.steady(64);
  EXPECT_EQ(rig.stream.playbackStats().ringRecentres, 1u);
  rig.steady(4000);
  EXPECT_EQ(rig.stream.playbackStats().ringRecentres, 1u);
  EXPECT_GT(rig.stream.playbackStats().ringSlips, 0u);
  EXPECT_EQ(rig.stream.captureStats().ringOverruns, 0u);
  rig.stream.resetFillRange();
  rig.steady(100);
  EXPECT_LE(rig.stream.playbackStats().ringFillMax, 64u + 12u);
  EXPECT_EQ(rig.cb.frames, 48);
}

// A playback URB that finds the ring short of a whole URB, in an otherwise
// steady stream, repeats the last frame and counts the underrun; the
// callback still gets every frame.
TEST(UsbAudioStream, PlaybackUnderrunRepeatsAndCounts) {
  FeedbackRig rig(96);
  rig.steady(100);
  const uint64_t before = rig.stream.playbackStats().ringUnderruns;
  rig.complete(false);  // the 48 frames the ring holds between URBs
  EXPECT_EQ(rig.stream.playbackStats().ringUnderruns, before);
  rig.complete(false);
  EXPECT_EQ(rig.stream.playbackStats().ringUnderruns, before + 1);
  EXPECT_EQ(rig.cb.frames, 48);
}

// With no feedback endpoint the device's clock shows in what capture
// delivers, and playback follows it frame for frame: the ring never moves.
TEST(UsbAudioStream, PlaybackFollowsCaptureWithoutFeedback) {
  FeedbackRig rig(96, /*feedback=*/false);
  rig.steady(100);
  rig.stream.resetFillRange();
  const uint64_t underruns = rig.stream.playbackStats().ringUnderruns;
  long captured = 0, played = 0;
  int most = 0, least = 1000;
  for (int i = 0; i < 5000; ++i) {
    const int extra = i % 20 == 0 ? 1 : 0;  // +1000 ppm
    rig.complete(true, extra);
    captured += 48 + extra;
    rig.complete(false);
    played += rig.cb.frames;
    most = std::max(most, rig.cb.frames);
    least = std::min(least, rig.cb.frames);
  }
  EXPECT_NEAR(static_cast<double>(played), static_cast<double>(captured), 1.0);
  EXPECT_EQ(most, 49);
  EXPECT_EQ(least, 48);
  EXPECT_EQ(rig.stream.playbackStats().ringRecentres, 0u);
  EXPECT_EQ(rig.stream.playbackStats().ringSlips, 0u);
  EXPECT_EQ(rig.stream.playbackStats().ringUnderruns, underruns);
  EXPECT_LE(rig.stream.playbackStats().ringFillMax - rig.stream.playbackStats().ringFillMin, 2u);
}

// A feedback value far from nominal can still ask for no more than a frame
// either way: the buffers and the endpoint's packets are sized for that.
TEST(UsbAudioStream, PacingNeverMovesMoreThanAFrame) {
  FeedbackRig rig(96);
  rig.stream.clock().setFeedback(6.0 * 1.1, 6);
  rig.steady(50);
  EXPECT_EQ(rig.cb.frames, 49);
  Urb* play = firstOf(rig.transport, /*capture=*/false);
  EXPECT_LE(play->buffer.size(), 49u * kBpf);
}

// The queued URBs cover a pump that is a few milliseconds late. One later
// than that ran every queue dry: an xrun, whatever the counts say.
TEST(UsbAudioStream, APumpLaterThanTheQueueIsAnXrun) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream::Options options;
  options.urbsInFlight = 4;
  uint64_t now = 1;
  options.nowNs = [&now] { return now; };
  UsbAudioStream stream(testConfig(), options, transport, cb);
  ASSERT_TRUE(stream.start());
  const auto reap = [&](bool capture, uint64_t afterMs) {
    now += afterMs * 1000 * 1000;
    Urb* urb = firstOf(transport, capture);
    FakeTransport::fillFull(urb);
    transport.complete(urb);
    ASSERT_TRUE(stream.pumpOnce(0));
  };
  for (int i = 0; i < 10; ++i) {
    reap(true, 1);
    reap(false, 0);
  }
  reap(true, 4);  // late, but the fourth URB was still queued
  reap(false, 0);
  EXPECT_EQ(stream.playbackStats().xruns, 0u);
  reap(true, 5);
  EXPECT_EQ(stream.playbackStats().xruns, 1u);
}

// Stopping and starting again reuses the same URBs: the transport keeps
// kernel state for each one.
TEST(UsbAudioStream, RestartReusesItsUrbs) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(feedbackConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  const std::vector<Urb*> first = transport.inFlight;
  stream.stop();
  EXPECT_EQ(stream.inFlightCount(), 0);
  transport.completed.clear();
  ASSERT_TRUE(stream.start());
  EXPECT_EQ(transport.inFlight, first);
  EXPECT_FALSE(stream.clock().hasFeedback());
}

// The device captures ~200 ppm faster than it asks to play: the ring is held
// on target by single-frame slips, never a step, and the DSP still gets
// exactly the frames played.
TEST(UsbAudioStream, FeedbackPacingSlipsAFrameForCaptureDrift) {
  FeedbackRig rig(96);
  rig.complete(true);
  rig.complete(true);
  for (int i = 0; i < 6000; ++i) {
    rig.complete(true, i % 100 == 0 ? 1 : 0);  // +10 frames/s at 48 kHz
    rig.complete(false);
    ASSERT_EQ(rig.cb.frames, 48);
  }
  const auto& stats = rig.stream.playbackStats();
  EXPECT_EQ(stats.ringRecentres, 0u);
  // 60 extra frames, all slipped but the quarter URB the ring may sit off
  // target before slipping (and the frame arriving as the test ends).
  EXPECT_LE(stats.ringSlips, 60u);
  EXPECT_GE(stats.ringSlips, 60u - 12u - 1u);
  rig.stream.resetFillRange();
  rig.steady(64);
  EXPECT_GE(rig.stream.playbackStats().ringFillMin, 96u - 24u);
  EXPECT_LE(rig.stream.playbackStats().ringFillMax, 96u + 24u);
}

// A slipped URB is the same signal, a frame faster or slower: a ramp in
// stays a straight ramp out.
TEST(UsbAudioStream, StretchResamplesLinearly) {
  std::vector<float> ramp(50);
  for (int i = 0; i < 49; ++i) ramp[static_cast<size_t>(i)] = static_cast<float>(i);
  // 49 frames into 48: the step grows to 48/47.
  std::vector<float> shrink = ramp;
  UsbAudioStream::stretchForTest(shrink.data(), 1, 49, 48);
  for (int i = 0; i < 48; ++i)
    EXPECT_NEAR(shrink[static_cast<size_t>(i)], i * 48.0 / 47.0, 1e-4);
  // 47 frames into 48: the step shrinks to 46/47.
  std::vector<float> grow = ramp;
  UsbAudioStream::stretchForTest(grow.data(), 1, 47, 48);
  for (int i = 0; i < 48; ++i)
    EXPECT_NEAR(grow[static_cast<size_t>(i)], i * 46.0 / 47.0, 1e-4);
}

// A start that leaves the ring in band but off target is aligned once the
// stream settles, without counting a glitch, and left alone after that.
TEST(UsbAudioStream, FeedbackPacingAlignsTheRingOnceAtStart) {
  FeedbackRig rig(96);
  for (int i = 0; i < 2; ++i) rig.complete(true);  // one URB over target
  rig.steady(63);
  EXPECT_EQ(rig.stream.playbackStats().ringFillMax, 144u);
  rig.steady(1);  // the 64th playback URB aligns
  rig.stream.resetFillRange();
  rig.steady(300);
  EXPECT_EQ(rig.stream.playbackStats().ringFillMin, 96u);
  EXPECT_EQ(rig.stream.playbackStats().ringFillMax, 96u);
  EXPECT_EQ(rig.stream.playbackStats().ringRecentres, 0u);
}

TEST(UsbAudioStream, FeedbackReapUsesItsOwnPacketCountAtLargerAudioUrbs) {
  // The feedback URB keeps its 8-packet cadence while the audio URBs grow
  // (96-frame URBs = 16 packets at 48 kHz): it is walked by its own packet
  // count, not the audio URBs'.
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream::Options options;
  options.urbMs = 2;
  UsbAudioStream stream(feedbackConfig(), options, transport, cb);
  ASSERT_TRUE(stream.start());

  Urb* fb = firstFeedback(transport);
  ASSERT_NE(fb, nullptr);
  ASSERT_EQ(fb->packetLengths.size(), 8u);
  // 6.003 frames per microframe in 16.16 = +501 ppm at 48 kHz high speed.
  const uint32_t raw = 393413;
  for (size_t p = 0; p < fb->packetLengths.size(); ++p) {
    uint8_t* at = fb->buffer.data() + p * 4;
    at[0] = static_cast<uint8_t>(raw & 0xff);
    at[1] = static_cast<uint8_t>((raw >> 8) & 0xff);
    at[2] = static_cast<uint8_t>((raw >> 16) & 0xff);
    at[3] = static_cast<uint8_t>((raw >> 24) & 0xff);
    fb->packetActual[p] = 4;
    fb->packetStatus[p] = 0;
  }
  transport.complete(fb);
  ASSERT_TRUE(stream.pumpOnce(0));

  EXPECT_EQ(stream.feedbackStats().feedbackErrors, 0u);
  EXPECT_NEAR(pacedPpm(stream.clock()), 501.0, 1.0);
}

TEST(UsbAudioStream, FeedbackSubmitFailureFallsBackInsteadOfStopping) {
  FakeTransport transport;
  RecordingCallback cb;
  transport.rejectFeedbackSubmits = true;
  UsbAudioStream stream(feedbackConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(transport.inFlight.size(), 6u);  // audio URBs unaffected
  EXPECT_FALSE(stream.clock().hasFeedback());
  EXPECT_EQ(stream.feedbackStats().feedbackErrors, 3u);
}

TEST(UsbAudioStream, FeedbackThatStopsExpires) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream::Options options;
  uint64_t now = 1;
  options.nowNs = [&now] { return now; };
  UsbAudioStream stream(feedbackConfig(), options, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* fb = firstFeedback(transport);
  ASSERT_NE(fb, nullptr);
  const uint32_t raw = 393216;  // 6.0 in 16.16
  for (int p = 0; p < 8; ++p) {
    uint8_t* at = fb->buffer.data() + static_cast<size_t>(p) * 4;
    at[0] = static_cast<uint8_t>(raw & 0xff);
    at[1] = static_cast<uint8_t>((raw >> 8) & 0xff);
    at[2] = static_cast<uint8_t>((raw >> 16) & 0xff);
    at[3] = static_cast<uint8_t>((raw >> 24) & 0xff);
    fb->packetActual[p] = 4;
    fb->packetStatus[p] = 0;
  }
  transport.rejectFeedbackSubmits = true;  // the endpoint stops taking URBs
  transport.complete(fb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_TRUE(stream.clock().hasFeedback());
  EXPECT_TRUE(stream.running());

  // The audio keeps running on the last value, then, two seconds on with
  // no new one, without it: playback follows capture.
  now += 2100ull * 1000 * 1000;
  Urb* cap = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(cap);
  transport.complete(cap);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_TRUE(stream.running());
  EXPECT_FALSE(stream.clock().hasFeedback());
}

// A full-speed device reports 10.14 in three bytes, per 1 ms frame.
TEST(UsbAudioStream, ReadsTenFourteenFeedback) {
  StreamConfig cfg = feedbackConfig();
  cfg.speed = UsbSpeed::full;
  cfg.playbackPacketsPerMs = 1;
  cfg.capturePacketsPerMs = 1;
  cfg.feedbackBytes = 3;
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(cfg, {}, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* fb = firstFeedback(transport);
  ASSERT_NE(fb, nullptr);
  const uint32_t raw = static_cast<uint32_t>(48.024 * 16384.0);  // +500 ppm
  // One report, then empty packets while the endpoint has nothing new.
  fb->buffer[0] = static_cast<uint8_t>(raw & 0xff);
  fb->buffer[1] = static_cast<uint8_t>((raw >> 8) & 0xff);
  fb->buffer[2] = static_cast<uint8_t>((raw >> 16) & 0xff);
  fb->packetActual[0] = 3;
  transport.complete(fb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_TRUE(stream.clock().hasFeedback());
  EXPECT_NEAR(pacedPpm(stream.clock()), 500.0, 5.0);
  EXPECT_EQ(stream.feedbackStats().feedbackErrors, 0u);
}

// One packet a millisecond, as at full speed, and 16-bit samples: the URBs,
// the packets and the conversion all follow the configuration.
TEST(UsbAudioStream, FullSpeedSixteenBitStream) {
  StreamConfig cfg = testConfig();
  cfg.speed = UsbSpeed::full;
  cfg.playbackPacketsPerMs = 1;
  cfg.capturePacketsPerMs = 1;
  cfg.playback = {2, 2, 16};
  cfg.capture = {1, 2, 16};
  FakeTransport transport;
  RecordingCallback cb;
  cb.outValue = 0.5f;
  UsbAudioStream::Options options;
  options.ringTargetFrames = 48;
  UsbAudioStream stream(cfg, options, transport, cb);
  ASSERT_TRUE(stream.start());
  EXPECT_EQ(stream.callbackFrames(), 48);

  Urb* cap = firstOf(transport, /*capture=*/true);
  ASSERT_EQ(cap->packetLengths.size(), 1u);
  EXPECT_EQ(cap->packetLengths[0], 49u * 2);  // room for a frame over
  for (int f = 0; f < 48; ++f) {
    cap->buffer[static_cast<size_t>(f) * 2] = 0x00;
    cap->buffer[static_cast<size_t>(f) * 2 + 1] = 0x40;  // 0x4000: half scale
  }
  cap->packetActual[0] = 48 * 2;
  transport.complete(cap);
  ASSERT_TRUE(stream.pumpOnce(0));

  Urb* play = firstOf(transport, /*capture=*/false);
  FakeTransport::fillFull(play);
  transport.complete(play);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(cb.frames, 48);
  EXPECT_EQ(cb.inChannels, 1);
  EXPECT_FLOAT_EQ(cb.lastIn[0], 0.5f);
  EXPECT_FLOAT_EQ(cb.lastIn[47], 0.5f);
  ASSERT_EQ(play->packetLengths.size(), 1u);
  EXPECT_EQ(play->packetLengths[0], 48u * 4);
  ASSERT_EQ(play->buffer.size(), 48u * 4);
  EXPECT_EQ(play->buffer[0], 0x00);
  EXPECT_EQ(play->buffer[1], 0x40);
  EXPECT_EQ(play->buffer[48 * 4 - 1], 0x40);
}

// A high-speed endpoint with a 1 ms interval sends the millisecond in one
// packet; each direction keeps its own cadence.
TEST(UsbAudioStream, DirectionsKeepTheirOwnPacketCadence) {
  StreamConfig cfg = testConfig();
  cfg.playbackPacketsPerMs = 1;
  cfg.capturePacketsPerMs = 4;
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(cfg, {}, transport, cb);
  ASSERT_TRUE(stream.start());
  Urb* play = firstOf(transport, /*capture=*/false);
  ASSERT_EQ(play->packetLengths.size(), 1u);
  EXPECT_EQ(play->packetLengths[0], 48u * kBpf);
  Urb* cap = firstOf(transport, /*capture=*/true);
  ASSERT_EQ(cap->packetLengths.size(), 4u);
  EXPECT_EQ(cap->packetLengths[0], 13u * kBpf);
}

// --- Recovery paths ---------------------------------------------------------

UsbAudioStream::Options fastRetryOptions() {
  UsbAudioStream::Options opts;
  opts.submitAttempts = 3;
  opts.submitBackoffMicros = 0;  // keep the host suite instant
  return opts;
}

TEST(UsbAudioStream, TransientSubmitFailuresAreRetried) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), fastRetryOptions(), transport, cb);
  transport.failNextSubmits = 2;  // first capture URB fails twice, then lands
  ASSERT_TRUE(stream.start());
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(transport.inFlight.size(), 6u);
  EXPECT_EQ(stream.captureStats().submitFailures, 2u);
  EXPECT_EQ(stream.captureStats().submitRetries, 2u);
}

TEST(UsbAudioStream, ExhaustedSubmitKeepsStreamRunningAndRequeues) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), fastRetryOptions(), transport, cb);
  ASSERT_TRUE(stream.start());

  transport.failNextSubmits = 3;  // exhausts one resubmit's budget
  Urb* urb = firstOf(transport, /*capture=*/true);
  ASSERT_NE(urb, nullptr);
  FakeTransport::fillFull(urb);
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  // The failed URB is deferred, not dropped: audio keeps running.
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(stream.inFlightCount(), 5);
  EXPECT_EQ(stream.captureStats().submitFailures, 3u);
  EXPECT_EQ(stream.captureStats().xruns, 1u);

  // The next pump drains the deferred queue before blocking in reap (it
  // returns false because no reap completed, but the URB is back in flight).
  stream.pumpOnce(0);
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(stream.inFlightCount(), 6);
}

TEST(UsbAudioStream, SubmitFailureOnGoneDeviceQuiesces) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), fastRetryOptions(), transport, cb);
  ASSERT_TRUE(stream.start());

  transport.rejectSubmits = true;
  transport.gone = true;
  Urb* urb = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(urb);
  transport.complete(urb);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_FALSE(stream.running());
  EXPECT_EQ(stream.captureStats().submitFailures, 1u);  // no retry budget burned
}

TEST(UsbAudioStream, StartFailureDiscardsOutstandingUrbs) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), fastRetryOptions(), transport, cb);
  // The capture URB lands, the playback one never does: start must unwind
  // the URBs already handed to the kernel before returning.
  transport.rejectPlaybackSubmits = true;
  EXPECT_FALSE(stream.start());
  EXPECT_FALSE(stream.running());
  EXPECT_EQ(stream.inFlightCount(), 0);
  EXPECT_GE(transport.discards, 1);
  EXPECT_EQ(stream.playbackStats().submitFailures, 3u);
}

TEST(UsbAudioStream, DiscardedUrbCountsOneXrunAndResubmits) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), fastRetryOptions(), transport, cb);
  ASSERT_TRUE(stream.start());

  // Simulate a device-side error burst: cancel an in-flight capture URB.
  // The kernel reaps it with -ECONNRESET; that is one xrun, not eight.
  ASSERT_EQ(stream.discardOneInFlight(), 1);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_TRUE(stream.running());
  EXPECT_EQ(stream.captureStats().xruns, 1u);
  EXPECT_EQ(transport.inFlight.size(), 6u);  // resubmitted after the error
}

TEST(UsbAudioStream, AnErroredUrbIsOneXrun) {
  FakeTransport transport;
  RecordingCallback cb;
  UsbAudioStream stream(testConfig(), {}, transport, cb);
  ASSERT_TRUE(stream.start());

  Urb* first = firstOf(transport, /*capture=*/true);
  FakeTransport::fillFull(first);
  transport.complete(first);
  ASSERT_TRUE(stream.pumpOnce(0));

  Urb* second = firstOf(transport, /*capture=*/true);
  ASSERT_NE(second, nullptr);
  second->status = -104;
  transport.complete(second);
  ASSERT_TRUE(stream.pumpOnce(0));
  EXPECT_EQ(stream.captureStats().xruns, 1u);  // not one per packet
  EXPECT_TRUE(stream.running());
}

}  // namespace
}  // namespace t3k::usb
