#pragma once

// Builders for the class-specific USB control requests that set an audio
// device's sample rate: on the UAC2 clock source, or the UAC1 endpoint.
// Every builder returns the exact byte fields of the setup packet plus the
// payload; the unit tests pin them against hand-computed hex.

#include <cstdint>

namespace t3k::usb {

struct CtrlRequest {
  uint8_t bmRequestType = 0;
  uint8_t bRequest = 0;
  uint16_t wValue = 0;
  uint16_t wIndex = 0;
  uint16_t wLength = 0;
  uint8_t data[8] = {};
};

namespace uac {

// Class request codes. UAC1 (A.9) has one per attribute and direction;
// UAC2 (A.14) one per attribute, read or written by bmRequestType's
// direction bit. A UAC2 device may ignore a UAC1 code until it times out.
constexpr uint8_t kUac1SetCur = 0x01;
constexpr uint8_t kUac2Cur = 0x01;
constexpr uint8_t kUac2Range = 0x02;
// Control selectors.
constexpr uint8_t kCsSamFreq = 0x01;       // UAC2 clock source
constexpr uint8_t kCxClockSelector = 0x01; // UAC2 clock selector
constexpr uint8_t kCsSamplingFreq = 0x01;  // UAC1 endpoint

/** UAC2: set CUR of the clock source's SAM_FREQ_CONTROL, the rate as uint32 LE. */
CtrlRequest uac2SetSampleRate(uint8_t acInterface, uint8_t clockSourceId, uint32_t rate);
/** UAC2: read CUR of the same control. */
CtrlRequest uac2GetSampleRate(uint8_t acInterface, uint8_t clockSourceId);
/** UAC2: read RANGE of SAM_FREQ_CONTROL (min/max/resolution triplets behind a
    wNumSubRanges header). wLength covers 8 ranges. */
CtrlRequest uac2GetSampleRateRange(uint8_t acInterface, uint8_t clockSourceId);

/** UAC2: read CUR of a clock selector, its current input pin, 1-based. */
CtrlRequest uac2GetClockSelector(uint8_t acInterface, uint8_t selectorId);

/** UAC1 SET_CUR on the endpoint's SAMPLING_FREQ_CONTROL: rate as 3-byte LE. */
CtrlRequest uac1SetSampleRate(uint8_t endpointAddress, uint32_t rate);

}  // namespace uac
}  // namespace t3k::usb
