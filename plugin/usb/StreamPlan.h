#pragma once

// From a device's descriptors to a running stream's configuration, and the
// control requests that put the device into it.
//
// planStream() chooses, per direction, the streaming altsetting to use: a
// linear PCM format the converters handle, at the wanted rate, whose packets
// fit the endpoint. It prefers the deepest sample format (24 bits is all the
// float side keeps) and, between equals, the one the device lists first.
// startDevice() then sets the sample rate and selects the altsettings, in
// the order each class version wants.
//
// Both are plain C++ over descriptors and a ControlPort, so every choice and
// the request order are tested on the host.

#include <cstdint>
#include <string>
#include <vector>

#include "UacControl.h"
#include "UacDescriptors.h"
#include "UsbAudioTypes.h"

namespace t3k::usb {

/** The most channels a stream may carry in one direction. */
constexpr int kMaxStreamChannels = 32;

/** Choose how to stream at sampleRate. False, with the reason in error,
    when the device has no duplex PCM stream this driver can run. */
bool planStream(const ConfigTree& tree, UsbSpeed speed, uint32_t sampleRate,
                StreamConfig& config, std::string& error);

/** The rates among candidates the device can stream at. */
std::vector<uint32_t> streamableRates(const ConfigTree& tree, UsbSpeed speed,
                                      const std::vector<uint32_t>& candidates);

/** The bus speed to assume when the system cannot report it: UAC2 devices
    are high speed almost without exception, UAC1 devices full speed. */
UsbSpeed likelySpeed(const ConfigTree& tree);

/** A device's control endpoint. */
class ControlPort {
 public:
  virtual ~ControlPort() = default;
  /** One control transfer; response holds what an IN request returned. */
  virtual bool control(const CtrlRequest& request, std::vector<uint8_t>& response) = 0;
  /** Standard SET_INTERFACE. */
  virtual bool setInterface(int interfaceNumber, int altSetting) = 0;
};

/** Set the sample rate and select the streaming altsettings. A device that
    cannot be told the rate passes when it reports, or can only have, the
    wanted one. False, with the reason in error, otherwise. */
bool startDevice(ControlPort& port, const StreamConfig& config, std::string& error);

/** Those of the candidate rates the device's clock runs at: a UAC2 clock
    source lists its ranges. All of them when it does not say, or names none
    of them. The control interface must be held. */
std::vector<uint32_t> clockRates(ControlPort& port, const StreamConfig& config,
                                 const std::vector<uint32_t>& candidates);

/** Back to the zero-bandwidth altsettings: the device stops streaming. */
void idleDevice(ControlPort& port, const StreamConfig& config);

/** The interfaces a stream uses, control first: the ones that must be
    held before startDevice(). */
std::vector<int> streamInterfaces(const StreamConfig& config);

}  // namespace t3k::usb
