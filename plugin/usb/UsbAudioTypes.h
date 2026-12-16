#pragma once

// Configuration and result types for the USB audio driver core. This header
// (and everything under plugin/usb) is plain C++: no JUCE, no JNI, no OS
// headers, so the whole core builds and tests on the host.

#include <cstddef>
#include <cstdint>

namespace t3k::usb {

enum class UacVersion : uint8_t { uac1, uac2 };

/** The bus speed the device runs at. It sets the packet cadence (a packet
    every 125 us microframe at high speed, every 1 ms frame at full speed)
    and the unit of the explicit feedback value. SuperSpeed audio devices
    keep the high-speed cadence and count as high. */
enum class UsbSpeed : uint8_t { full, high };

/** One direction's sample layout on the wire, from its altsetting's Type I
    format and the terminal it streams. Input and output differ on most
    interfaces (the Polar Go captures 4 channels and plays 2). */
struct WireFormat {
  uint8_t channels = 2;
  /** Bytes per sample slot (bSubslotSize): 2 = 16-bit, 3 = packed 24-bit,
      4 = a 32-bit slot with the sample left-justified. All little-endian. */
  uint8_t subslotBytes = 3;
  /** bBitResolution from the Type I format descriptor (e.g. 24). */
  uint8_t bitResolution = 24;

  int bytesPerFrame() const { return channels * subslotBytes; }
};

/** A UAC2 clock: the clock source a stream's terminal names, or the sources
    a clock selector chooses among, in pin order. */
struct ClockPath {
  static constexpr int kMaxSources = 4;
  uint8_t selectorId = 0;  // 0: no selector, sourceIds[0] is the clock
  uint8_t sourceIds[kMaxSources] = {};
  /** The source's sampling frequency can be set (not only read). */
  bool settable[kMaxSources] = {};
  uint8_t sources = 0;

  bool operator==(const ClockPath& other) const {
    if (selectorId != other.selectorId || sources != other.sources) return false;
    for (int i = 0; i < sources; ++i)
      if (sourceIds[i] != other.sourceIds[i]) return false;
    return true;
  }
};

/**
 * Everything needed to run one duplex stream on one device: StreamPlan
 * chooses it from the descriptors, the control path (startDevice) puts the
 * device into it, and UsbAudioStream runs it.
 */
struct StreamConfig {
  UacVersion uac = UacVersion::uac2;
  UsbSpeed speed = UsbSpeed::high;
  uint32_t sampleRate = 48000;
  WireFormat playback;
  WireFormat capture;
  /** Data endpoint addresses including the direction bit. */
  uint8_t playbackEndpoint = 0x02;
  uint8_t captureEndpoint = 0x81;
  /** Packets each data endpoint moves per millisecond, from the bus speed
      and the endpoint's bInterval: 8, 4, 2 or 1 at high speed, 1 at full. */
  uint8_t playbackPacketsPerMs = 8;
  uint8_t capturePacketsPerMs = 8;
  /** Explicit feedback endpoint address, or 0 when playback is paced from
      the capture stream (implicit feedback, adaptive endpoints). */
  uint8_t feedbackEndpoint = 0;
  /** Bytes to ask for per feedback packet (3 or 4; the device decides
      which it sends). */
  uint8_t feedbackBytes = 4;
  /** The playback data endpoint is synchronous (bmAttributes bits 3:2 =
      11): the device clock follows the USB frame clock, so every packet
      carries exactly the nominal frame count. */
  bool playbackSynchronous = false;
  /** The streaming altsettings (0 is zero bandwidth) and their interfaces. */
  uint8_t playbackAltsetting = 1;
  uint8_t captureAltsetting = 1;
  uint8_t playbackInterface = 1;
  uint8_t captureInterface = 2;
  /** AudioControl interface number (wIndex low byte of class requests). */
  uint8_t controlInterface = 0;
  /** UAC2: the clock behind each direction (usually one and the same). */
  ClockPath playbackClock;
  ClockPath captureClock;
  /** UAC1: the data endpoint has a sampling frequency control. */
  bool playbackRateControl = false;
  bool captureRateControl = false;
  /** UAC1: the altsetting runs at this one rate only, so a device that
      refuses to be told the rate is at it anyway. */
  bool playbackSingleRate = false;
  bool captureSingleRate = false;

  /** Frames in one millisecond at the nominal rate. */
  int framesPerMs() const { return static_cast<int>(sampleRate / 1000); }
  /** The explicit feedback value's nominal: frames per microframe at high
      speed, per frame at full speed. */
  double feedbackNominal() const {
    return static_cast<double>(sampleRate) / (speed == UsbSpeed::high ? 8000.0 : 1000.0);
  }
};

/** Per-direction counters. */
struct StreamStats {
  uint64_t urbsReaped = 0;
  /** Breaks in the stream: URBs or packets that failed or came back the
      wrong size, periods lost on the wire, and reaps so late that the
      queued URBs ran out. */
  uint64_t xruns = 0;
  /** Service periods this direction lost on the wire: it fell a URB behind
      the other direction (each one is also an xrun). */
  uint64_t slotMisses = 0;
  /** Explicit feedback endpoint (the feedback stats only): packets and
      URBs that failed. */
  uint64_t feedbackErrors = 0;
  /** The capture ring's policy: output underruns, where the last frame was
      repeated, and input overruns, where the oldest frames were dropped. */
  uint64_t ringUnderruns = 0;
  uint64_t ringOverruns = 0;
  /** The capture ring fill each playback URB found, lowest and highest
      since UsbAudioStream::resetFillRange(). */
  size_t ringFillMin = SIZE_MAX;
  size_t ringFillMax = 0;
  /** Corrections to the capture ring: steps back to its target after a
      disruption pushed it out of band (each one a glitch), and
      single-frame slips that track drift (inaudible). */
  uint64_t ringRecentres = 0;
  uint64_t ringSlips = 0;
  /** Rejected submit() attempts, and those retried in place. A URB that
      is still refused waits in the deferred queue. */
  uint64_t submitFailures = 0;
  uint64_t submitRetries = 0;
};

}  // namespace t3k::usb
