#pragma once

// Parser for USB Audio Class configuration descriptors: interfaces,
// alternate settings, endpoints, the AudioControl entity graph (terminals,
// clock sources/selectors, feature units) and the AudioStreaming format
// descriptors (subslot size, bit resolution, sample rates), for UAC1 and
// UAC2.
//
// Plain C++ over a raw descriptor blob (the bytes of Android's
// UsbDeviceConnection.getRawDescriptors()), so the whole parser runs on the
// host against captured fixtures. Unknown class-specific subtypes are
// skipped by their bLength, never rejected: real devices carry plenty of
// vendor extensions. Only the first configuration is read: it is the one a
// host selects.

#include <cstdint>
#include <vector>

#include "UsbAudioTypes.h"

namespace t3k::usb {

struct EndpointInfo {
  uint8_t address = 0;     // bEndpointAddress (incl. direction bit)
  uint8_t attributes = 0;  // bmAttributes
  uint16_t maxPacketSize = 0;  // wMaxPacketSize, as written
  uint8_t interval = 0;
  /** UAC1: the address of the endpoint that carries this data endpoint's
      feedback (bSynchAddress), or 0. UAC1 has no usage bits to mark it. */
  uint8_t syncAddress = 0;
  /** UAC1: the endpoint has a sampling frequency control (class-specific
      endpoint descriptor, bmAttributes bit 0). */
  bool rateControl = false;

  /** Bytes one service interval can carry: the packet size times the
      transactions per microframe a high-bandwidth endpoint adds. */
  int maxPacketBytes() const {
    return (maxPacketSize & 0x7ff) * (1 + ((maxPacketSize >> 11) & 0x3));
  }

  bool isOut() const { return (address & 0x80) == 0; }
  uint8_t transferType() const { return attributes & 0x3; }
  uint8_t syncType() const { return (attributes >> 2) & 0x3; }
  uint8_t usageType() const { return (attributes >> 4) & 0x3; }
  bool isIsochronous() const { return transferType() == 0x1; }
  bool isBulk() const { return transferType() == 0x2; }
  /** Explicit feedback endpoint by its usage type (01), as UAC2 marks it. */
  bool isFeedback() const { return isIsochronous() && usageType() == 0x1; }
  /** Sync type Synchronous: the device clock follows the USB frame clock. */
  bool isSynchronous() const { return isIsochronous() && syncType() == 0x3; }
  /** Implicit feedback data endpoint (UAC2 usage type 10): a capture
      stream that paces playback; no feedback endpoint exists. */
  bool isImplicitFeedbackData() const { return isIsochronous() && usageType() == 0x2; }
};

struct Entity {
  enum class Kind : uint8_t {
    inputTerminal,
    outputTerminal,
    clockSource,
    clockSelector,
    featureUnit,
    other,
  };
  Kind kind = Kind::other;
  uint8_t id = 0;
  /** The AudioControl interface that declares it: ids are only unique
      within one. */
  uint8_t interfaceNumber = 0;
  uint8_t sourceId = 0;       // output terminals / feature units
  uint8_t cSourceId = 0;      // UAC2: which clock source feeds this entity
  uint8_t channels = 0;       // input terminals: bNrChannels (UAC2 rates/format omit it)
  uint8_t clockType = 0;      // clock sources: bits 1:0 of bmAttributes
  bool clockFrequencyControl = false;  // the frequency can be read (UAC2)
  bool clockSettable = false;          // and set: bmControls bits 1:0 = 11
  std::vector<uint8_t> pins;           // selector/feature inputs
  uint8_t bSubtype = 0;                // the descriptor subtype as declared
};

struct FormatInfo {
  bool present = false;
  /** The stream is linear PCM (bmFormats bit 0, or UAC1's wFormatTag 1),
      as opposed to float, compressed or raw data. */
  bool pcm = true;
  uint8_t channels = 0;
  uint8_t subslotBytes = 0;
  uint8_t bitResolution = 0;
  /** UAC1: the tSamFreq list. UAC2: empty (rates live on the clock
      source's sampling frequency control, not here). */
  std::vector<uint32_t> sampleRates;
  bool continuous = false;
  uint32_t minRate = 0, maxRate = 0;
};

struct AltSetting {
  uint8_t interfaceNumber = 0;
  uint8_t altSetting = 0;
  uint8_t ifaceClass = 0, ifaceSubClass = 0, ifaceProtocol = 0;
  std::vector<EndpointInfo> endpoints;
  FormatInfo format;
  /** AS general: bTerminalLink, the AC entity this stream attaches to. */
  uint8_t terminalLink = 0;
  uint8_t bDelay = 0;

  bool isAudioControl() const { return ifaceClass == 1 && ifaceSubClass == 1; }
  bool isAudioStreaming() const { return ifaceClass == 1 && ifaceSubClass == 2; }
  bool hasDataEndpoint() const;
  const EndpointInfo* dataEndpoint() const;
  const EndpointInfo* feedbackEndpoint() const;
};

struct ConfigTree {
  std::vector<AltSetting> altSettings;
  std::vector<Entity> entities;

  UacVersion uacVersion() const;
  /** All altsettings of one streaming interface with a data endpoint. */
  std::vector<const AltSetting*> streamingAlts(bool out) const;
  /** Every audio-class interface (control, streaming, MIDI), or only the
      AudioControl ones, in descriptor order. */
  std::vector<int> audioInterfaces(bool controlOnly = false) const;

  /** The AudioControl interface a streaming altsetting belongs to: the
      one listed before it (a device can carry a second audio function,
      like the Polar Go's MIDI, with an AudioControl interface of its own). */
  uint8_t controlInterfaceFor(const AltSetting& streaming) const;
  /** An entity of one AudioControl interface, or nullptr. */
  const Entity* entity(uint8_t controlInterface, uint8_t id) const;
};

/** Parse a descriptor blob as getRawDescriptors() returns it (the device
    descriptor, then the configurations). Returns false on a malformed
    header; partial trees are still filled. */
bool parseConfig(const uint8_t* data, size_t len, ConfigTree& out);

}  // namespace t3k::usb
