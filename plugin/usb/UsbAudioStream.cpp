#include "UsbAudioStream.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

#include "PcmConvert.h"

namespace t3k::usb {
namespace {

// URB-level statuses the kernel reports on reap (they are -errno).
constexpr int kErrShutdown = -108;   // device unplugged
constexpr int kErrNoDevice = -19;

// A feedback URB's packets, whatever the audio URBs' length: the endpoint
// reports at its own interval, and pacing only needs its latest value.
constexpr int kFeedbackPackets = 8;
// Bytes in the shortest feedback value (10.14).
constexpr uint32_t kMinFeedbackBytes = 3;

bool isDeviceGone(int status) {
  return status == kErrShutdown || status == kErrNoDevice;
}

}  // namespace

UsbAudioStream::UsbAudioStream(const StreamConfig& config, const Options& options,
                               UrbTransport& transport, Callback& callback)
    : config_(config),
      options_(options),
      transport_(transport),
      callback_(callback),
      playbackPackets_(std::max(options.urbMs, 1) * std::max<int>(config.playbackPacketsPerMs, 1)),
      playbackFramesPerPacket_(config.framesPerMs() / std::max<int>(config.playbackPacketsPerMs, 1)),
      capturePackets_(std::max(options.urbMs, 1) * std::max<int>(config.capturePacketsPerMs, 1)),
      captureFramesPerPacket_(config.framesPerMs() / std::max<int>(config.capturePacketsPerMs, 1)),
      playbackBytesPerFrame_(config.playback.bytesPerFrame()),
      captureBytesPerFrame_(config.capture.bytesPerFrame()),
      targetFill_(options.ringTargetFrames > 0 ? options.ringTargetFrames
                                               : std::max<size_t>(options.ringFrames / 2, 1)),
      captureRing_(options.ringFrames, config.capture.bytesPerFrame()),
      // Pacing adds at most a frame to the nominal URB, and a slip reads one
      // more than that.
      inScratch_(static_cast<size_t>(callbackFrames() + 2) * config.capture.channels, 0.0f),
      wireScratch_(static_cast<size_t>(callbackFrames() + 2) * config.capture.bytesPerFrame(), 0),
      outScratch_(static_cast<size_t>(callbackFrames() + 2) * config.playback.channels,
                  0.0f) {}

int UsbAudioStream::callbackFrames() const {
  return std::max(options_.urbMs, 1) * config_.framesPerMs();
}

int UsbAudioStream::inFlightCount() const {
  int n = 0;
  for (const auto& u : urbs_) {
    if (u->inFlight) ++n;
  }
  return n;
}

void UsbAudioStream::prepareCaptureUrb(Urb& urb) {
  urb.isCapture = true;
  urb.status = 0;  // cleared here so a retried URB starts clean
  urb.endpoint = config_.captureEndpoint;
  urb.packetLengths.assign(static_cast<size_t>(capturePackets_), 0);
  urb.packetActual.assign(static_cast<size_t>(capturePackets_), 0);
  urb.packetStatus.assign(static_cast<size_t>(capturePackets_), 0);
  // A capture packet may run a frame over nominal: leave room for it and
  // believe the actual length on reap.
  const uint32_t packetMax =
      static_cast<uint32_t>((captureFramesPerPacket_ + 1) * captureBytesPerFrame_);
  for (uint32_t& len : urb.packetLengths) len = packetMax;
  urb.buffer.assign(static_cast<size_t>(packetMax) * static_cast<size_t>(capturePackets_), 0);
}

void UsbAudioStream::prepareFeedbackUrb(Urb& urb) {
  urb.isCapture = true;   // IN direction
  urb.status = 0;
  urb.isFeedback = true;
  urb.endpoint = config_.feedbackEndpoint;
  urb.packetLengths.assign(kFeedbackPackets,
                           std::max<uint32_t>(config_.feedbackBytes, kMinFeedbackBytes));
  urb.packetActual.assign(kFeedbackPackets, 0);
  urb.packetStatus.assign(kFeedbackPackets, 0);
  urb.buffer.assign(static_cast<size_t>(urb.packetLengths[0]) * kFeedbackPackets,
                    0);
}

void UsbAudioStream::preparePlaybackUrb(Urb& urb) {
  urb.isCapture = false;
  urb.status = 0;
  urb.endpoint = config_.playbackEndpoint;
  urb.packetLengths.assign(static_cast<size_t>(playbackPackets_), 0);
  urb.packetActual.assign(static_cast<size_t>(playbackPackets_), 0);
  urb.packetStatus.assign(static_cast<size_t>(playbackPackets_), 0);

  // The difference from nominal is never more than a frame (the scratch
  // buffers and the endpoint's packet size allow for one) and goes on the
  // last packet.
  const int nominalTotal = callbackFrames();
  const size_t fill = captureRing_.readAvailable();
  playbackStats_.ringFillMin = std::min(playbackStats_.ringFillMin, fill);
  playbackStats_.ringFillMax = std::max(playbackStats_.ringFillMax, fill);
  const int frames = paceFrames();
  const int adjust = frames - nominalTotal;

  for (int p = 0; p < playbackPackets_; ++p) {
    const int packetFrames =
        playbackFramesPerPacket_ + (p == playbackPackets_ - 1 ? adjust : 0);
    urb.packetLengths[static_cast<size_t>(p)] =
        static_cast<uint32_t>(packetFrames * playbackBytesPerFrame_);
  }
  urb.buffer.assign(static_cast<size_t>(frames) * static_cast<size_t>(playbackBytesPerFrame_), 0);

  // The callback works straight into the URB: capture ring in, wire bytes
  // out.
  // Not while start() primes the pool: the ring is still empty then.
  const CaptureCorrection fix = running_ ? correctCapture(fill, frames) : CaptureCorrection{};
  if (fix.skip > 0) captureRing_.skip(fix.skip);
  const int captured = frames + fix.slip;
  const size_t fresh = static_cast<size_t>(captured) - fix.hold;
  // A short capture repeats the last frame rather than handing the
  // callback a hole, and the underrun is counted. A hold repeats it on
  // purpose instead.
  if (fresh > 0) captureRing_.readOrRepeat(wireScratch_.data(), fresh);
  for (size_t f = fresh; f < static_cast<size_t>(captured); ++f) {
    uint8_t* dst = wireScratch_.data() + f * captureBytesPerFrame_;
    if (f == 0) std::memset(dst, 0, static_cast<size_t>(captureBytesPerFrame_));
    else std::memcpy(dst, dst - captureBytesPerFrame_, static_cast<size_t>(captureBytesPerFrame_));
  }
  playbackStats_.ringUnderruns = captureRing_.underruns();
  pcm::wireToFloat(wireScratch_.data(), inScratch_.data(), static_cast<size_t>(captured),
                   config_.capture.channels, config_.capture.subslotBytes);
  if (fix.slip != 0) stretch(inScratch_.data(), config_.capture.channels, captured, frames);
  std::fill(outScratch_.begin(), outScratch_.end(), 0.0f);
  callback_.process(inScratch_.data(), config_.capture.channels, outScratch_.data(),
                    config_.playback.channels, frames);
  pcm::floatToWire(outScratch_.data(), urb.buffer.data(), static_cast<size_t>(frames),
                   config_.playback.channels, config_.playback.subslotBytes);
}

int UsbAudioStream::paceFrames() {
  const int nominal = callbackFrames();
  // A synchronous endpoint's clock is the USB frame clock: a frame more or
  // less would only double or drop a sample.
  if (config_.playbackSynchronous) return nominal;
  if (clock_.hasFeedback()) {
    captureSurplus_ = 0;
    return std::clamp(clock_.feedbackFrames(nominal), nominal - 1, nominal + 1);
  }
  // No feedback value: capture and playback run on the device's one clock,
  // so playback follows capture frame for frame.
  const int adjust = std::clamp(captureSurplus_, -1, 1);
  captureSurplus_ -= adjust;
  return nominal + adjust;
}

UsbAudioStream::CaptureCorrection UsbAudioStream::correctCapture(size_t fill, int frames) {
  // Capture and playback URBs interleave, so the fill at any one playback
  // URB swings by up to a URB; the average over ~64 URBs is what has moved.
  constexpr int kSettleUrbs = 64;
  // A device's capture can run a little off what it asks to play. A frame
  // every 64 URBs corrects up to ~330 ppm at 1 ms, and spaces the slips far
  // enough apart that a run of them is no pitch bend.
  constexpr int kUrbsPerSlip = 64;
  const double sample = static_cast<double>(fill);
  fillAverage_ = fillAveraged_ ? fillAverage_ + (sample - fillAverage_) / kSettleUrbs : sample;
  fillAveraged_ = true;
  ++urbsSinceSlip_;

  const double target = static_cast<double>(targetFill_);
  const double urb = static_cast<double>(callbackFrames());
  const double offset = fillAverage_ - target;
  // A disruption (below a URB is an underrun waiting to happen, two URBs
  // over is input sitting in the ring for nothing) is undone in one step,
  // and so is the start's offset once the start-up backlog has settled:
  // the audio has only just begun.
  const bool outOfBand = offset < urb - target || offset > 2.0 * urb;
  const bool starting = urbsSinceStart_ >= 0;
  const bool aligning = starting && ++urbsSinceStart_ >= kSettleUrbs;
  if (aligning) urbsSinceStart_ = -1;
  CaptureCorrection fix;
  if (outOfBand || (aligning && std::abs(offset) > urb / 2)) {
    if (!starting) ++playbackStats_.ringRecentres;
    fillAverage_ = target;
    const long step = std::lround(offset);
    if (step > 0) fix.skip = static_cast<size_t>(step);
    else fix.hold = std::min(static_cast<size_t>(-step), static_cast<size_t>(frames));
    return fix;
  }
  // Drift: one frame more or less, spread across this URB by stretch(),
  // once the average is a quarter URB off target.
  if (urbsSinceSlip_ >= kUrbsPerSlip && frames >= 8 && std::abs(offset) > urb / 4) {
    fix.slip = offset > 0 ? 1 : -1;
    fillAverage_ -= fix.slip;
    urbsSinceSlip_ = 0;
    ++playbackStats_.ringSlips;
  }
  return fix;
}

void UsbAudioStream::stretch(float* data, int channels, int from, int to) {
  // Linear interpolation, in place: shrinking reads at or ahead of each
  // write, so it runs forward; growing reads at or behind, so backward.
  const double step = static_cast<double>(from - 1) / static_cast<double>(to - 1);
  const auto frameAt = [&](int i) {
    const double pos = i * step;
    const int i0 = std::min(static_cast<int>(pos), from - 1);
    const float frac = i0 + 1 < from ? static_cast<float>(pos - i0) : 0.0f;
    float* dst = data + static_cast<size_t>(i) * channels;
    const float* a = data + static_cast<size_t>(i0) * channels;
    for (int ch = 0; ch < channels; ++ch) {
      const float x0 = a[ch];
      dst[ch] = frac > 0.0f ? x0 + frac * (a[channels + ch] - x0) : x0;
    }
  };
  if (to < from)
    for (int i = 0; i < to; ++i) frameAt(i);
  else
    for (int i = to - 1; i >= 0; --i) frameAt(i);
}

void UsbAudioStream::handleCapture(Urb& urb) {
  ++captureStats_.urbsReaped;
  // One URB-level error (e.g. -ECONNRESET after DISCARDURB, or a protocol
  // error) counts as one xrun; the per-packet checks below would otherwise
  // report the same failure once per packet.
  const bool urbError = urb.status != 0;
  if (urbError) noteXrun(captureStats_);

  size_t offset = 0;
  const int capturePackets = static_cast<int>(urb.packetLengths.size());
  for (int p = 0; p < capturePackets; ++p) {
    // A packet more than a frame off nominal is an xrun.
    const uint32_t nominal =
        static_cast<uint32_t>(captureFramesPerPacket_ * captureBytesPerFrame_);
    const uint32_t actual = urb.packetActual[p];
    const uint32_t tolerance = static_cast<uint32_t>(captureBytesPerFrame_);
    const bool sound = urb.packetStatus[p] == 0 && actual + tolerance >= nominal &&
                       actual <= nominal + tolerance;
    if (!urbError && !sound) noteXrun(captureStats_);
    // What a sound packet carries over nominal is the device's clock
    // showing; playback follows it (paceFrames).
    if (!urbError && sound)
      captureSurplus_ = std::clamp(
          captureSurplus_ +
              static_cast<int>(actual / static_cast<uint32_t>(captureBytesPerFrame_)) -
              captureFramesPerPacket_,
          -callbackFrames(), callbackFrames());
    if (actual > 0 && urb.packetStatus[p] == 0)
      captureRing_.writeDropOldest(urb.buffer.data() + offset,
                                   actual / static_cast<size_t>(captureBytesPerFrame_));
    offset += urb.packetLengths[p];
  }
  // writeDropOldest always accepts; frames the consumer never saw are
  // counted as overruns.
  captureStats_.ringOverruns = captureRing_.overruns();

  // Feedback stops arriving if its endpoint stalls: a value two seconds
  // old is dropped, and playback follows capture instead.
  if (options_.nowNs && clock_.hasFeedback() && lastFeedbackNs_ != 0) {
    const uint64_t now = options_.nowNs();
    if (now > lastFeedbackNs_ && now - lastFeedbackNs_ > 2ull * 1000 * 1000 * 1000)
      clock_.clearFeedback();
  }
}

void UsbAudioStream::handleFeedback(Urb& urb) {
  size_t offset = 0;
  const uint8_t* lastValid = nullptr;
  size_t lastBytes = 0;

  // The feedback URB has its own packet count. An endpoint that reports
  // less often than it is polled answers the polls in between with an
  // empty packet.
  const int packets = static_cast<int>(urb.packetLengths.size());
  for (int p = 0; p < packets; ++p) {
    const uint32_t actual = std::min(urb.packetActual[p], urb.packetLengths[p]);
    if (urb.packetStatus[p] != 0) {
      ++feedbackStats_.feedbackErrors;
    } else if (actual >= kMinFeedbackBytes) {
      lastValid = urb.buffer.data() + offset;
      lastBytes = actual;
    }
    offset += urb.packetLengths[p];
  }

  if (lastValid == nullptr) return;  // no usable packet: the last value stands

  clock_.setFeedback(ClockModel::parseFeedback(lastValid, lastBytes), config_.feedbackNominal());
  if (options_.nowNs && clock_.hasFeedback()) lastFeedbackNs_ = options_.nowNs();
}

void UsbAudioStream::checkUrbLead() {
  if (config_.captureEndpoint == 0 || config_.playbackEndpoint == 0) return;
  // Both directions complete one URB per period, so captured minus played
  // URBs, read as each playback URB completes, only swings by one as the
  // two complete in either order. A move of two means one direction lost a
  // period: its URB went out a period late, and every URB after it. (A miss
  // that lands on an order swing shows at the next swing back.) usbfs hands
  // back no frame number for a completed URB, so a lost period shows no
  // other way.
  const int64_t lead = static_cast<int64_t>(captureStats_.urbsReaped) -
                       static_cast<int64_t>(playbackStats_.urbsReaped);
  if (leadWarmup_ > 0) {  // the start submits and completes in bursts
    if (--leadWarmup_ == 0) leadMin_ = leadMax_ = lead;
    return;
  }
  if (lead >= leadMin_ + 2) {
    ++playbackStats_.slotMisses;
    noteXrun(playbackStats_);
    leadMin_ = lead - 1;
    leadMax_ = lead;
  } else if (lead <= leadMax_ - 2) {
    ++captureStats_.slotMisses;
    noteXrun(captureStats_);
    leadMin_ = lead;
    leadMax_ = lead + 1;
  } else {
    leadMin_ = std::min(leadMin_, lead);
    leadMax_ = std::max(leadMax_, lead);
  }
}

void UsbAudioStream::handlePlayback(Urb& urb) {
  ++playbackStats_.urbsReaped;
  const bool urbError = urb.status != 0;
  if (urbError) noteXrun(playbackStats_);

  for (size_t p = 0; p < urb.packetLengths.size() && !urbError; ++p)
    if (urb.packetStatus[p] != 0 || urb.packetActual[p] != urb.packetLengths[p])
      noteXrun(playbackStats_);
  checkUrbLead();
}

bool UsbAudioStream::submitWithRetry(Urb& urb, StreamStats& stats) {
  const int attempts = std::max(options_.submitAttempts, 1);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (transport_.submit(&urb)) return true;
    ++stats.submitFailures;
    // A dead device is not a transient failure: let the caller quiesce
    // rather than burn the retry budget on every remaining URB.
    if (transport_.deviceGone()) return false;
    if (attempt + 1 < attempts) {
      ++stats.submitRetries;
      if (options_.submitBackoffMicros > 0) {
        std::this_thread::sleep_for(
            std::chrono::microseconds(options_.submitBackoffMicros));
      }
    }
  }
  return false;
}

bool UsbAudioStream::resubmit(Urb& urb) {
  if (!running_) return false;
  if (urb.isFeedback) {
    prepareFeedbackUrb(urb);
  } else if (urb.isCapture) {
    prepareCaptureUrb(urb);
  } else {
    preparePlaybackUrb(urb);
  }
  urb.inFlight = true;
  StreamStats& stats =
      urb.isFeedback ? feedbackStats_ : (urb.isCapture ? captureStats_ : playbackStats_);
  if (!submitWithRetry(urb, stats)) {
    urb.inFlight = false;
    if (urb.isFeedback) {
      // Feedback is an aid: this URB drops out and the audio keeps running.
      // With none left the value expires, and playback follows capture.
      ++feedbackStats_.feedbackErrors;
      return false;
    }
    if (transport_.deviceGone()) {
      running_ = false;  // unplug: quiesce
      return false;
    }
    // Transient: keep the URB for the next pump instead of shrinking the
    // pool permanently. The gap is an xrun, not a teardown.
    noteXrun(stats);
    retryQueue_.push_back(&urb);
    return false;
  }
  return true;
}

bool UsbAudioStream::drainRetryQueue() {
  if (retryQueue_.empty()) return false;
  std::vector<Urb*>& still = retryScratch_;
  still.clear();
  bool submittedAny = false;
  for (Urb* urb : retryQueue_) {
    if (!running_) break;
    StreamStats& stats = urb->isFeedback
                             ? feedbackStats_
                             : (urb->isCapture ? captureStats_ : playbackStats_);
    urb->inFlight = true;
    if (submitWithRetry(*urb, stats)) {
      submittedAny = true;
      continue;
    }
    urb->inFlight = false;
    if (transport_.deviceGone()) {
      running_ = false;
      break;
    }
    still.push_back(urb);
  }
  retryQueue_.swap(still);
  return submittedAny;
}

bool UsbAudioStream::start() {
  if (running_) return true;
  retryQueue_.clear();
  captureRing_.clear();
  lastFeedbackNs_ = 0;
  lastPumpNs_ = 0;
  captureSurplus_ = 0;
  fillAveraged_ = false;
  urbsSinceStart_ = 0;
  urbsSinceSlip_ = 0;
  leadWarmup_ = 64;
  clock_.reset();

  // The pool is built once and reused across restarts: the transport keeps
  // its own state per URB.
  if (urbs_.empty()) {
    const int n = std::max(options_.urbsInFlight, 1);
    const auto add = [this](bool capture, bool feedback) {
      urbs_.push_back(std::make_unique<Urb>());
      urbs_.back()->isCapture = capture;
      urbs_.back()->isFeedback = feedback;
    };
    for (int i = 0; i < n; ++i) {
      if (config_.captureEndpoint != 0) add(true, false);
      if (config_.playbackEndpoint != 0) add(false, false);
      if (config_.feedbackEndpoint != 0) add(true, true);
    }
    retryQueue_.reserve(urbs_.size());
    retryScratch_.reserve(urbs_.size());
  }
  for (auto& u : urbs_) {
    if (u->isFeedback) {
      prepareFeedbackUrb(*u);
    } else if (u->isCapture) {
      prepareCaptureUrb(*u);
    } else {
      // Room for the frame pacing may add, so refilling never allocates.
      u->buffer.reserve(static_cast<size_t>(callbackFrames() + 1) *
                        static_cast<size_t>(playbackBytesPerFrame_));
      preparePlaybackUrb(*u);
    }
  }
  running_ = true;
  for (auto& u : urbs_) {
    u->inFlight = true;
    StreamStats& stats =
        u->isFeedback ? feedbackStats_ : (u->isCapture ? captureStats_ : playbackStats_);
    if (!submitWithRetry(*u, stats)) {
      u->inFlight = false;
      if (u->isFeedback) {
        ++feedbackStats_.feedbackErrors;  // an aid: the audio runs without it
        continue;
      }
      running_ = false;
      // Take back whatever already went to the kernel.
      stop();
      return false;
    }
  }
  return true;
}

void UsbAudioStream::stop() {
  if (!running_ && inFlightCount() == 0 && retryQueue_.empty()) return;
  running_ = false;
  // Deferred URBs never reached the kernel; dropping them is enough.
  retryQueue_.clear();
  for (auto& u : urbs_) {
    if (u->inFlight) transport_.discard(u.get());
  }
  // The kernel reaps discarded URBs with -ECONNRESET; collect them so no URB
  // object is freed while the driver still holds it.
  for (int tries = 0; inFlightCount() > 0 && tries < 64; ++tries) {
    Urb* urb = transport_.reap(50);
    if (urb == nullptr) continue;
    urb->inFlight = false;
  }
}

int UsbAudioStream::discardOneInFlight() {
  for (auto& u : urbs_) {
    if (u->inFlight) {
      transport_.discard(u.get());
      return 1;
    }
  }
  return 0;
}

bool UsbAudioStream::pumpOnce(int timeoutMs) {
  // A transient submit failure leaves the URB out of flight; retry it before
  // blocking in reap, or a persistent-but-recovering condition would spin
  // the pool down to nothing.
  if (running_) drainRetryQueue();
  if (!running_) return false;

  Urb* urb = transport_.reap(timeoutMs);
  if (urb == nullptr) {
    if (transport_.deviceGone()) {
      running_ = false;  // unplug during operation: quiesce
      return false;
    }
    // A zero timeout is a non-blocking probe used to drain ready completions;
    // only a real wait that expires late counts as an xrun.
    if (running_ && timeoutMs > 0) noteXrun(captureStats_);  // late reap
    return false;
  }
  urb->inFlight = false;
  // Reaps further apart than the URBs queued ahead cover: every queue ran
  // dry in between, whatever the counts say.
  if (options_.nowNs) {
    const uint64_t now = options_.nowNs();
    const uint64_t queued = static_cast<uint64_t>(std::max(options_.urbsInFlight, 1)) *
                            static_cast<uint64_t>(std::max(options_.urbMs, 1)) * 1000000ull;
    if (lastPumpNs_ != 0 && now > lastPumpNs_ && now - lastPumpNs_ > queued)
      noteXrun(playbackStats_);
    lastPumpNs_ = now;
  }
  if (isDeviceGone(urb->status)) {
    running_ = false;  // unplug: stop resubmitting
    return true;
  }
  if (urb->isFeedback) {
    handleFeedback(*urb);
  } else if (urb->isCapture) {
    handleCapture(*urb);
  } else {
    handlePlayback(*urb);
  }
  if (running_) resubmit(*urb);
  return true;
}

}  // namespace t3k::usb
