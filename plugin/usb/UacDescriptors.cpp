#include "UacDescriptors.h"

#include <algorithm>
#include <cstring>

namespace t3k::usb {
namespace {

// Standard descriptor types (USB 2.0 chapter 9).
constexpr uint8_t kDescConfig = 0x02;
constexpr uint8_t kDescInterface = 0x04;
constexpr uint8_t kDescEndpoint = 0x05;
constexpr uint8_t kDescCsInterface = 0x24;
constexpr uint8_t kDescCsEndpoint = 0x25;

// Audio class-specific AC/AS subtypes (UAC1 and UAC2).
constexpr uint8_t kCsAcHeader = 0x01;
constexpr uint8_t kCsInputTerminal = 0x02;
constexpr uint8_t kCsOutputTerminal = 0x03;
constexpr uint8_t kCsMixerUnit = 0x04;
constexpr uint8_t kCsSelectorUnit = 0x05;
constexpr uint8_t kCsFeatureUnit = 0x06;
constexpr uint8_t kCsProcessingUnit = 0x07;
constexpr uint8_t kCsClockSource = 0x0A;
constexpr uint8_t kCsClockSelector = 0x0B;
constexpr uint8_t kCsAsGeneral = 0x01;
constexpr uint8_t kCsFormatType = 0x02;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le24(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16);
}

}  // namespace

bool AltSetting::hasDataEndpoint() const { return dataEndpoint() != nullptr; }

const EndpointInfo* AltSetting::dataEndpoint() const {
  const EndpointInfo* feedback = feedbackEndpoint();
  for (const auto& e : endpoints) {
    if (e.isIsochronous() && &e != feedback) return &e;
  }
  return nullptr;
}

const EndpointInfo* AltSetting::feedbackEndpoint() const {
  for (const auto& e : endpoints) {
    if (e.isFeedback()) return &e;
  }
  // UAC1: the data endpoint names it.
  for (const auto& data : endpoints) {
    if (data.syncAddress == 0) continue;
    for (const auto& e : endpoints)
      if (&e != &data && e.address == data.syncAddress && e.isIsochronous()) return &e;
  }
  return nullptr;
}

UacVersion ConfigTree::uacVersion() const {
  // Protocol 0x20 on an AudioControl interface is the UAC2 marker; UAC1 uses
  // 0x00/0x01/0x02 there.
  for (const auto& a : altSettings) {
    if (a.isAudioControl()) {
      return a.ifaceProtocol == 0x20 ? UacVersion::uac2 : UacVersion::uac1;
    }
  }
  return UacVersion::uac2;
}

std::vector<const AltSetting*> ConfigTree::streamingAlts(bool out) const {
  std::vector<const AltSetting*> result;
  for (const auto& a : altSettings) {
    if (!a.isAudioStreaming() || !a.hasDataEndpoint()) continue;
    const EndpointInfo* ep = a.dataEndpoint();
    if (ep->isOut() == out) result.push_back(&a);
  }
  return result;
}

std::vector<int> ConfigTree::audioInterfaces(bool controlOnly) const {
  std::vector<int> interfaces;
  for (const auto& a : altSettings) {
    if (a.ifaceClass != 1 || (controlOnly && !a.isAudioControl())) continue;
    if (std::find(interfaces.begin(), interfaces.end(), a.interfaceNumber) == interfaces.end())
      interfaces.push_back(a.interfaceNumber);
  }
  return interfaces;
}

uint8_t ConfigTree::controlInterfaceFor(const AltSetting& streaming) const {
  // An audio function lists its AudioControl interface first, then the
  // streaming interfaces that belong to it.
  uint8_t control = 0;
  bool found = false;
  for (const auto& a : altSettings) {
    if (a.isAudioControl()) {
      control = a.interfaceNumber;
      found = true;
    }
    if (&a == &streaming) break;
  }
  if (!found)
    for (const auto& a : altSettings)
      if (a.isAudioControl()) return a.interfaceNumber;
  return control;
}

const Entity* ConfigTree::entity(uint8_t controlInterface, uint8_t id) const {
  for (const auto& e : entities)
    if (e.interfaceNumber == controlInterface && e.id == id) return &e;
  return nullptr;
}

bool parseConfig(const uint8_t* data, size_t len, ConfigTree& out) {
  if (data == nullptr || len < 9) return false;

  // Parse state: which interface/altsetting a class-specific descriptor
  // belongs to.
  int curIface = -1;
  int curAlt = -1;
  uint8_t curClass = 0, curSubClass = 0, curProtocol = 0;
  AltSetting* cur = nullptr;
  bool uac2Entities = true;  // set by the AC header's bcdADC
  bool configSeen = false;

  size_t pos = 0;
  while (pos + 2 <= len) {
    const uint8_t bLength = data[pos];
    const uint8_t bType = data[pos + 1];
    if (bLength < 2 || pos + bLength > len) break;  // truncated tail
    const uint8_t* d = data + pos;

    switch (bType) {
      case kDescConfig:
        if (configSeen) {  // a second configuration: not the one in use
          pos = len;
          continue;
        }
        configSeen = true;
        break;

      case kDescInterface:
        if (bLength >= 9) {
          curIface = d[2];
          curAlt = d[3];
          curClass = d[5];
          curSubClass = d[6];
          curProtocol = d[7];
          out.altSettings.emplace_back();
          cur = &out.altSettings.back();
          cur->interfaceNumber = static_cast<uint8_t>(curIface);
          cur->altSetting = static_cast<uint8_t>(curAlt);
          cur->ifaceClass = curClass;
          cur->ifaceSubClass = curSubClass;
          cur->ifaceProtocol = curProtocol;
        }
        break;

      case kDescEndpoint:
        if (bLength >= 7 && cur != nullptr) {
          EndpointInfo e;
          e.address = d[2];
          e.attributes = d[3];
          e.maxPacketSize = le16(d + 4);
          e.interval = d[6];
          // The audio class's 9-byte endpoint form: bRefresh, bSynchAddress.
          if (bLength >= 9 && cur->isAudioStreaming() && cur->ifaceProtocol != 0x20)
            e.syncAddress = d[8];
          cur->endpoints.push_back(e);
        }
        break;

      case kDescCsInterface:
        if (cur == nullptr || bLength < 3) break;
        if (cur->isAudioControl()) {
          Entity ent;
          ent.bSubtype = d[2];
          ent.interfaceNumber = cur->interfaceNumber;
          switch (d[2]) {
            case kCsAcHeader: {
              // bcdADC tells UAC1 (1.xx) from UAC2 (2.xx); the entity layouts
              // below branch on it. The header itself is not an entity.
              if (bLength >= 5) uac2Entities = d[4] >= 2;
              break;
            }
            case kCsInputTerminal:
              if (bLength >= 8) {
                ent.kind = Entity::Kind::inputTerminal;
                ent.id = d[3];
                // UAC2 Input Terminal (17 bytes): id, type, assoc, bCSourceID,
                // channels, ... The clock source lives at offset 7 and
                // bNrChannels at offset 8. UAC1 carries it at offset 7.
                if (uac2Entities && bLength >= 8) {
                  ent.cSourceId = d[7];
                  if (bLength >= 9) ent.channels = d[8];
                } else if (!uac2Entities && bLength >= 8) {
                  ent.channels = d[7];
                }
              }
              break;
            case kCsOutputTerminal:
              if (bLength >= 8) {
                ent.kind = Entity::Kind::outputTerminal;
                ent.id = d[3];
                // bSourceID: offset 7 in both UAC1 and UAC2. UAC2 adds
                // bCSourceID at offset 8 (the 12-byte form).
                ent.sourceId = d[7];
                if (uac2Entities && bLength >= 9) ent.cSourceId = d[8];
              }
              break;
            case kCsMixerUnit:
            case kCsSelectorUnit: {
              // UAC2 mixer/selector: bUnitID then bNrInPins + baSourceID[].
              // Kept as `other`; the channel-resolution pass walks them.
              if (bLength >= 5) {
                ent.kind = Entity::Kind::other;
                ent.id = d[3];
                const uint8_t pins = d[4];
                for (uint8_t i = 0; i < pins && 5 + i < bLength; ++i)
                  ent.pins.push_back(d[5 + i]);
              }
              break;
            }
            case kCsProcessingUnit:
              if (bLength >= 5) {
                ent.kind = Entity::Kind::other;
                ent.id = d[3];
                ent.sourceId = d[4];
              }
              break;
            case kCsFeatureUnit:
              if (bLength >= 6) {
                ent.kind = Entity::Kind::featureUnit;
                ent.id = d[3];
                ent.sourceId = d[4];
                ent.pins.push_back(d[4]);
              }
              break;
            case kCsClockSource:
              if (bLength >= 6) {
                ent.kind = Entity::Kind::clockSource;
                ent.id = d[3];
                ent.clockType = d[4] & 0x3;
                ent.clockFrequencyControl = (d[5] & 0x3) != 0;
                ent.clockSettable = (d[5] & 0x3) == 0x3;
              }
              break;
            case kCsClockSelector:
              if (bLength >= 5) {
                ent.kind = Entity::Kind::clockSelector;
                ent.id = d[3];
                const uint8_t pins = d[4];
                for (uint8_t i = 0; i < pins && 5 + i < bLength; ++i) {
                  ent.pins.push_back(d[5 + i]);
                }
              }
              break;
            default:
              ent.kind = Entity::Kind::other;
              if (bLength >= 4) ent.id = d[3];
              break;
          }
          // The AC header is bookkeeping, not an entity.
          if (ent.bSubtype != kCsAcHeader &&
              (ent.kind != Entity::Kind::other || bLength >= 4)) {
            out.entities.push_back(ent);
          }
        } else if (cur->isAudioStreaming()) {
          switch (d[2]) {
            case kCsAsGeneral:
              if (bLength >= 7) {
                cur->terminalLink = d[3];
                cur->bDelay = d[4];
              }
              // UAC2 states the stream's channel count here (bNrChannels,
              // offset 10); UAC1 puts it in the format descriptor instead.
              if (cur->ifaceProtocol == 0x20 && bLength >= 11) cur->format.channels = d[10];
              // The data format: UAC2's bmFormats (bit 0 is PCM), UAC1's
              // wFormatTag (1 is PCM).
              if (cur->ifaceProtocol == 0x20) {
                if (bLength >= 10) cur->format.pcm = (d[6] & 0x1) != 0;
              } else if (bLength >= 7) {
                cur->format.pcm = le16(d + 5) == 0x0001;
              }
              break;
            case kCsFormatType:
              if (bLength >= 6 && d[3] == 0x01) {  // FORMAT_TYPE_I
                FormatInfo& f = cur->format;
                f.present = true;
                // UAC2 Type I: bFormatType, bSubslotSize, bBitResolution
                // (the AMS-22 emits exactly these 6 bytes; a longer form adds
                // bmChannelConfig/iChannelNames after them). UAC1 Type I has
                // bNrChannels first and 3-byte rates after bSamFreqType.
                const bool uac2 = cur->ifaceProtocol == 0x20;
                if (uac2) {
                  f.subslotBytes = d[4];
                  f.bitResolution = d[5];
                } else if (bLength >= 8) {
                  f.channels = d[4];
                  f.subslotBytes = d[5];
                  f.bitResolution = d[6];
                }
                if (!uac2 && bLength >= 10) {
                  const uint8_t freqType = d[7];
                  if (freqType == 0) {
                    f.continuous = true;
                    if (bLength >= 14) {
                      f.minRate = le24(d + 8);
                      f.maxRate = le24(d + 11);
                    }
                  } else {
                    for (uint8_t i = 0; i < freqType; ++i) {
                      const size_t off = 8 + static_cast<size_t>(i) * 3;
                      if (off + 3 <= bLength) f.sampleRates.push_back(le24(d + off));
                    }
                  }
                }
              }
              break;
            default:
              break;
          }
        }
        break;

      case kDescCsEndpoint:
        // UAC1 EP_GENERAL: bmAttributes bit 0 is the sampling frequency
        // control. (UAC2's rate lives on the clock source.)
        if (cur != nullptr && cur->isAudioStreaming() && cur->ifaceProtocol != 0x20 &&
            bLength >= 4 && d[2] == 0x01 && !cur->endpoints.empty())
          cur->endpoints.back().rateControl = (d[3] & 0x1) != 0;
        break;

      default:
        break;  // IAD, string, vendor: skip by bLength
    }

    pos += bLength;
  }

  // A UAC2 AS interface whose header leaves bNrChannels at 0 still has a
  // channel count: the terminal it links to (bTerminalLink). A capture AS
  // links to the USB streaming output terminal, so follow its source to the
  // input terminal that owns bNrChannels (the EVO8 is 6-in/6-out). UAC1
  // carries the count in the format descriptor.
  for (auto& alt : out.altSettings) {
    if (!alt.isAudioStreaming() || !alt.format.present || alt.terminalLink == 0 ||
        alt.ifaceProtocol != 0x20 || alt.format.channels != 0)
      continue;
    const uint8_t control = out.controlInterfaceFor(alt);
    const auto findEntity = [&out, control](uint8_t id) { return out.entity(control, id); };
    const Entity* e = findEntity(alt.terminalLink);
    // Walk OT -> feature/mixer/selector/processing -> input terminal. The
    // EVO8's capture runs OT 22 -> mixer 60 -> mic terminal 1, for example.
    for (int depth = 0; e != nullptr && depth < 8; ++depth) {
      if (e->kind == Entity::Kind::inputTerminal) break;
      const Entity* next = nullptr;
      if (e->sourceId != 0) {
        next = findEntity(e->sourceId);
      } else if (e->pins.size() == 1) {
        next = findEntity(e->pins[0]);
      }
      if (next == nullptr) break;
      e = next;
    }
    if (e != nullptr && e->kind == Entity::Kind::inputTerminal && e->channels > 0) {
      alt.format.channels = e->channels;
    } else if (alt.format.channels == 0) {
      // Vendor DSP graphs (the EVO8's extension units) can be opaque after a
      // mixer. The stream cannot carry more channels than the largest input
      // terminal, which is a sound upper bound for the AS description.
      uint8_t maxChannels = 0;
      for (const auto& ent : out.entities)
        if (ent.interfaceNumber == control && ent.kind == Entity::Kind::inputTerminal &&
            ent.channels > maxChannels)
          maxChannels = ent.channels;
      if (maxChannels > 0) alt.format.channels = maxChannels;
    }
  }

  return true;
}

}  // namespace t3k::usb
