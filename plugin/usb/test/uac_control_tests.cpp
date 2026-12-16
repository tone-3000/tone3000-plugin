// Control-request byte sequences, compared against hand-computed hex.
// These bytes are the device-facing contract; a mistake here is a device
// that silently ignores the request.

#include <cstdint>

#include "UacControl.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

void expectRequest(const CtrlRequest& r, uint8_t type, uint8_t req, uint16_t value,
                   uint16_t index, uint16_t length) {
  EXPECT_EQ(r.bmRequestType, type);
  EXPECT_EQ(r.bRequest, req);
  EXPECT_EQ(r.wValue, value);
  EXPECT_EQ(r.wIndex, index);
  EXPECT_EQ(r.wLength, length);
}

TEST(UacControl, Uac2SetSampleRate48k) {
  // bmRequestType=0x21, bRequest=0x01 (SET_CUR),
  // wValue=0x0100 (SAM_FREQ_CONTROL << 8),
  // wIndex=(clockSourceEntityId << 8) | acInterfaceNumber, wLength=4,
  // data = uint32 LE 48000 = 80 BB 00 00.
  const CtrlRequest r = uac::uac2SetSampleRate(/*acInterface=*/0, /*clockSourceId=*/2, 48000);
  expectRequest(r, 0x21, 0x01, 0x0100, 0x0200, 4);
  EXPECT_EQ(r.data[0], 0x80);
  EXPECT_EQ(r.data[1], 0xBB);
  EXPECT_EQ(r.data[2], 0x00);
  EXPECT_EQ(r.data[3], 0x00);
}

TEST(UacControl, Uac2GetSampleRateReadback) {
  const CtrlRequest r = uac::uac2GetSampleRate(0, 2);
  expectRequest(r, 0xA1, 0x01, 0x0100, 0x0200, 4);
}

TEST(UacControl, Uac2GetSampleRateRangeCoversEightRanges) {
  const CtrlRequest r = uac::uac2GetSampleRateRange(0, 2);
  expectRequest(r, 0xA1, 0x02, 0x0100, 0x0200, 2 + 12 * 8);
}

TEST(UacControl, Uac2GetClockSelectorPin) {
  // wValue=0x0100 (CX_CLOCK_SELECTOR_CONTROL << 8), wIndex=(selectorId << 8)
  // | acInterface, one byte back: the selected pin.
  const CtrlRequest r = uac::uac2GetClockSelector(1, 40);
  expectRequest(r, 0xA1, 0x01, 0x0100, 0x2801, 1);
}

TEST(UacControl, Uac1SetSampleRate44100) {
  // bmRequestType=0x22, bRequest=0x01, wValue=0x0100,
  // wIndex=endpointAddress, wLength=3, data = 3-byte LE 44100 = 44 AC 00.
  const CtrlRequest r = uac::uac1SetSampleRate(0x01, 44100);
  expectRequest(r, 0x22, 0x01, 0x0100, 0x0001, 3);
  EXPECT_EQ(r.data[0], 0x44);
  EXPECT_EQ(r.data[1], 0xAC);
  EXPECT_EQ(r.data[2], 0x00);
}

}  // namespace
}  // namespace t3k::usb
