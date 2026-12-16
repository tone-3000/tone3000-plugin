#include "StreamPlan.h"

#include <algorithm>

#include "PcmConvert.h"

namespace t3k::usb {
namespace {

bool isUac2(const AltSetting& alt) { return alt.ifaceProtocol == 0x20; }

// Packets per millisecond for a data endpoint, or 0 when its interval is
// longer than the 1 ms the stream's URBs are built from.
int packetsPerMs(const EndpointInfo& endpoint, UsbSpeed speed) {
  const int interval = std::max<int>(endpoint.interval, 1);  // 2^(interval-1) periods
  if (speed == UsbSpeed::full) return interval == 1 ? 1 : 0;
  return interval <= 4 ? 8 >> (interval - 1) : 0;
}

bool runsAt(const FormatInfo& format, uint32_t rate) {
  if (format.continuous) return rate >= format.minRate && rate <= format.maxRate;
  // No list: UAC2, where the clock source holds the rate.
  if (format.sampleRates.empty()) return true;
  return std::find(format.sampleRates.begin(), format.sampleRates.end(), rate) !=
         format.sampleRates.end();
}

WireFormat wireFormat(const AltSetting& alt) {
  WireFormat format;
  format.channels = alt.format.channels;
  format.subslotBytes = alt.format.subslotBytes;
  format.bitResolution = alt.format.bitResolution;
  return format;
}

// Why an altsetting cannot carry the stream, or nullptr when it can.
const char* unusable(const AltSetting& alt, bool out, UsbSpeed speed, uint32_t rate) {
  const FormatInfo& format = alt.format;
  if (!format.present || !format.pcm) return "no linear PCM format";
  if (!pcm::supportedSubslot(format.subslotBytes)) return "no 16-, 24- or 32-bit format";
  if (format.channels == 0 || format.channels > kMaxStreamChannels) return "an unusable channel count";
  if (!runsAt(format, rate)) return "no stream at this sample rate";
  const EndpointInfo& endpoint = *alt.dataEndpoint();
  const int packets = packetsPerMs(endpoint, speed);
  if (packets == 0) return "a packet interval longer than 1 ms";
  if (rate % (1000u * static_cast<unsigned>(packets)) != 0)
    return "a sample rate that does not divide into its packets";
  // Playback sends up to a frame over the nominal packet (none on a
  // synchronous endpoint); capture only has to hold the nominal one.
  const int frames = static_cast<int>(rate) / (1000 * packets);
  const int spare = out && !endpoint.isSynchronous() ? 1 : 0;
  const int bytes = (frames + spare) * wireFormat(alt).bytesPerFrame();
  if (endpoint.maxPacketBytes() > 0 && bytes > endpoint.maxPacketBytes())
    return "packets too small for this sample rate";
  return nullptr;
}

const AltSetting* chooseAlt(const ConfigTree& tree, bool out, UsbSpeed speed, uint32_t rate,
                            const char*& reason) {
  const AltSetting* best = nullptr;
  reason = "no stream";
  for (const AltSetting* alt : tree.streamingAlts(out)) {
    if (const char* why = unusable(*alt, out, speed, rate)) {
      reason = why;
      continue;
    }
    const auto depth = [](const AltSetting* a) {
      return std::min<int>(a->format.bitResolution, 24);
    };
    if (best == nullptr || depth(alt) > depth(best)) best = alt;
  }
  return best;
}

// The clock behind a streaming altsetting: its terminal's clock source, or
// the sources of the selector the terminal names.
ClockPath clockFor(const ConfigTree& tree, const AltSetting& alt, uint8_t control) {
  ClockPath path;
  const auto add = [&path](const Entity& source) {
    if (path.sources >= ClockPath::kMaxSources) return;
    path.sourceIds[path.sources] = source.id;
    path.settable[path.sources] = source.clockSettable;
    ++path.sources;
  };
  const Entity* terminal = tree.entity(control, alt.terminalLink);
  const Entity* clock =
      terminal != nullptr ? tree.entity(control, terminal->cSourceId) : nullptr;
  if (clock != nullptr && clock->kind == Entity::Kind::clockSource) {
    add(*clock);
  } else if (clock != nullptr && clock->kind == Entity::Kind::clockSelector) {
    path.selectorId = clock->id;
    for (uint8_t pin : clock->pins) {
      const Entity* source = tree.entity(control, pin);
      if (source != nullptr && source->kind == Entity::Kind::clockSource) add(*source);
    }
  }
  if (path.sources == 0) {
    // A graph this does not follow (a clock multiplier, say): the device's
    // settable clock source, or failing that its first.
    path.selectorId = 0;
    const Entity* fallback = nullptr;
    for (const auto& e : tree.entities) {
      if (e.interfaceNumber != control || e.kind != Entity::Kind::clockSource) continue;
      if (fallback == nullptr || (e.clockSettable && !fallback->clockSettable)) fallback = &e;
    }
    if (fallback != nullptr) add(*fallback);
  }
  return path;
}

uint32_t le32(const std::vector<uint8_t>& bytes) {
  return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
         (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

std::string hz(uint32_t rate) { return std::to_string(rate) + " Hz"; }

// The clock source in use, as an index into the path's: a selector's
// current pin says which.
int currentSource(ControlPort& port, const StreamConfig& config, const ClockPath& path) {
  std::vector<uint8_t> response;
  if (path.selectorId != 0 && path.sources > 1 &&
      port.control(uac::uac2GetClockSelector(config.controlInterface, path.selectorId),
                   response) &&
      !response.empty() && response[0] >= 1 && response[0] <= path.sources)
    return response[0] - 1;
  return 0;
}

// UAC2: the rate is a property of the clock source. As snd-usb-audio does,
// the clock is read first and set only when it differs, so that a clock
// already at the rate is not made to lock again, and a set the interface
// accepts is taken at its word.
bool setClockRate(ControlPort& port, const StreamConfig& config, const ClockPath& path,
                  std::string& error) {
  if (path.sources == 0) return true;  // no clock entity: nothing to set
  const int pin = currentSource(port, config, path) + 1;
  const uint8_t source = path.sourceIds[pin - 1];
  std::vector<uint8_t> response;

  // Reading the rate is optional for a device: 0 is a rate that is not known.
  uint32_t current = 0;
  if (port.control(uac::uac2GetSampleRate(config.controlInterface, source), response) &&
      response.size() >= 4)
    current = le32(response);
  if (current == config.sampleRate) return true;

  if (path.settable[pin - 1]) {
    if (port.control(
            uac::uac2SetSampleRate(config.controlInterface, source, config.sampleRate),
            response))
      return true;
  } else if (current == 0) {
    return true;  // fixed and unreadable: the descriptors are all there is
  }
  error = current != 0 ? "the interface runs at " + hz(current) + ", not " + hz(config.sampleRate)
                       : "the interface refused " + hz(config.sampleRate);
  return false;
}

// UAC1: the rate is a control on each data endpoint, where it has one.
bool setEndpointRate(ControlPort& port, const StreamConfig& config, uint8_t endpoint,
                     bool hasControl, bool singleRate, std::string& error) {
  if (!hasControl) return true;
  std::vector<uint8_t> response;
  if (port.control(uac::uac1SetSampleRate(endpoint, config.sampleRate), response) ||
      singleRate)
    return true;
  error = "the interface refused " + hz(config.sampleRate);
  return false;
}

}  // namespace

bool planStream(const ConfigTree& tree, UsbSpeed speed, uint32_t sampleRate,
                StreamConfig& config, std::string& error) {
  const char* reason = nullptr;
  const AltSetting* play = chooseAlt(tree, true, speed, sampleRate, reason);
  if (play == nullptr) {
    error = std::string("playback: ") + reason;
    return false;
  }
  const AltSetting* capture = chooseAlt(tree, false, speed, sampleRate, reason);
  if (capture == nullptr) {
    error = std::string("capture: ") + reason;
    return false;
  }
  if (isUac2(*play) != isUac2(*capture)) {
    error = "playback and capture use different audio class versions";
    return false;
  }
  const uint8_t control = tree.controlInterfaceFor(*play);
  if (tree.controlInterfaceFor(*capture) != control) {
    error = "playback and capture belong to different audio functions";
    return false;
  }

  config = StreamConfig{};
  config.uac = isUac2(*play) ? UacVersion::uac2 : UacVersion::uac1;
  config.speed = speed;
  config.sampleRate = sampleRate;
  config.controlInterface = control;

  const EndpointInfo& out = *play->dataEndpoint();
  config.playback = wireFormat(*play);
  config.playbackEndpoint = out.address;
  config.playbackInterface = play->interfaceNumber;
  config.playbackAltsetting = play->altSetting;
  config.playbackPacketsPerMs = static_cast<uint8_t>(packetsPerMs(out, speed));
  config.playbackSynchronous = out.isSynchronous();
  config.playbackRateControl = out.rateControl;
  config.playbackSingleRate = play->format.sampleRates.size() == 1;
  if (const EndpointInfo* feedback = play->feedbackEndpoint()) {
    config.feedbackEndpoint = feedback->address;
    config.feedbackBytes =
        static_cast<uint8_t>(std::clamp(feedback->maxPacketBytes(), 3, 4));
  }

  const EndpointInfo& in = *capture->dataEndpoint();
  config.capture = wireFormat(*capture);
  config.captureEndpoint = in.address;
  config.captureInterface = capture->interfaceNumber;
  config.captureAltsetting = capture->altSetting;
  config.capturePacketsPerMs = static_cast<uint8_t>(packetsPerMs(in, speed));
  config.captureRateControl = in.rateControl;
  config.captureSingleRate = capture->format.sampleRates.size() == 1;

  if (config.uac == UacVersion::uac2) {
    config.playbackClock = clockFor(tree, *play, control);
    config.captureClock = clockFor(tree, *capture, control);
  }
  return true;
}

std::vector<uint32_t> streamableRates(const ConfigTree& tree, UsbSpeed speed,
                                      const std::vector<uint32_t>& candidates) {
  std::vector<uint32_t> rates;
  StreamConfig config;
  std::string error;
  for (uint32_t rate : candidates)
    if (planStream(tree, speed, rate, config, error)) rates.push_back(rate);
  return rates;
}

UsbSpeed likelySpeed(const ConfigTree& tree) {
  for (const auto& alt : tree.altSettings)
    if (alt.isAudioStreaming()) return isUac2(alt) ? UsbSpeed::high : UsbSpeed::full;
  return UsbSpeed::high;
}

bool startDevice(ControlPort& port, const StreamConfig& config, std::string& error) {
  // From a known state: both streams stopped.
  idleDevice(port, config);

  const auto select = [&](uint8_t number, uint8_t alt, const char* what) {
    if (port.setInterface(number, alt)) return true;
    error = std::string("could not start ") + what;
    return false;
  };

  if (config.uac == UacVersion::uac2) {
    // The clock first, while nothing streams from it.
    if (!setClockRate(port, config, config.playbackClock, error)) return false;
    if (!(config.captureClock == config.playbackClock) &&
        !setClockRate(port, config, config.captureClock, error))
      return false;
    return select(config.playbackInterface, config.playbackAltsetting, "playback") &&
           select(config.captureInterface, config.captureAltsetting, "capture");
  }

  // UAC1: an endpoint exists only once its altsetting is selected.
  return select(config.playbackInterface, config.playbackAltsetting, "playback") &&
         select(config.captureInterface, config.captureAltsetting, "capture") &&
         setEndpointRate(port, config, config.playbackEndpoint, config.playbackRateControl,
                         config.playbackSingleRate, error) &&
         setEndpointRate(port, config, config.captureEndpoint, config.captureRateControl,
                         config.captureSingleRate, error);
}

std::vector<uint32_t> clockRates(ControlPort& port, const StreamConfig& config,
                                 const std::vector<uint32_t>& candidates) {
  const ClockPath& path = config.playbackClock;
  if (config.uac != UacVersion::uac2 || path.sources == 0) return candidates;
  const uint8_t source = path.sourceIds[currentSource(port, config, path)];
  // wNumSubRanges, then that many (min, max, resolution) triplets.
  std::vector<uint8_t> response;
  if (!port.control(uac::uac2GetSampleRateRange(config.controlInterface, source), response))
    return candidates;
  const auto le32At = [&response](size_t at) {
    return static_cast<uint32_t>(response[at]) | (static_cast<uint32_t>(response[at + 1]) << 8) |
           (static_cast<uint32_t>(response[at + 2]) << 16) |
           (static_cast<uint32_t>(response[at + 3]) << 24);
  };
  std::vector<uint32_t> rates;
  for (uint32_t rate : candidates) {
    for (size_t at = 2; at + 12 <= response.size(); at += 12) {
      const uint32_t min = le32At(at), max = le32At(at + 4), step = le32At(at + 8);
      if (rate < min || rate > max || (step != 0 && (rate - min) % step != 0)) continue;
      rates.push_back(rate);
      break;
    }
  }
  return rates.empty() ? candidates : rates;
}

void idleDevice(ControlPort& port, const StreamConfig& config) {
  port.setInterface(config.playbackInterface, 0);
  port.setInterface(config.captureInterface, 0);
}

std::vector<int> streamInterfaces(const StreamConfig& config) {
  std::vector<int> interfaces = {config.controlInterface};
  for (int number : {config.playbackInterface, config.captureInterface})
    if (std::find(interfaces.begin(), interfaces.end(), number) == interfaces.end())
      interfaces.push_back(number);
  return interfaces;
}

}  // namespace t3k::usb
