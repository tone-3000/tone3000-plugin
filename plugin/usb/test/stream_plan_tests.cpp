// StreamPlan: which altsettings, cadence, pacing and clock a device's
// descriptors lead to, and the control requests that start it.

#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "StreamPlan.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

ConfigTree fixture(const char* name) {
  const std::string path = std::string(T3K_USB_TEST_FIXTURES_DIR) + "/" + name;
  std::vector<uint8_t> raw(8192);
  FILE* f = std::fopen(path.c_str(), "rb");
  EXPECT_NE(f, nullptr) << path;
  const size_t len = f != nullptr ? std::fread(raw.data(), 1, raw.size(), f) : 0;
  if (f != nullptr) std::fclose(f);
  ConfigTree tree;
  EXPECT_TRUE(parseConfig(raw.data(), len, tree));
  return tree;
}

// One streaming altsetting of a hand-built UAC1 device.
struct Uac1Alt {
  uint8_t channels = 2;
  uint8_t subslot = 2;
  uint8_t bits = 16;
  std::vector<uint32_t> rates = {48000};
  uint16_t maxPacket = 200;
  uint8_t interval = 1;
  uint8_t attributes = 0x05;  // isochronous, asynchronous
  bool rateControl = true;
  uint8_t syncAddress = 0;    // a feedback endpoint at this address
  uint16_t formatTag = 0x0001;
};

struct Blob {
  std::vector<uint8_t> bytes;
  void add(std::initializer_list<uint8_t> b) { bytes.insert(bytes.end(), b); }
};

// A UAC1 device: AudioControl on interface 0, playback on 1, capture on 2,
// each with the given altsettings (numbered from 1).
ConfigTree uac1Device(const std::vector<Uac1Alt>& playback, const std::vector<Uac1Alt>& capture) {
  Blob b;
  b.add({0x09, 0x02, 0x00, 0x00, 0x03, 0x01, 0x00, 0x80, 0x32});
  b.add({0x09, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00});
  b.add({0x0A, 0x24, 0x01, 0x00, 0x01, 0x00, 0x00, 0x02, 0x01, 0x02});
  const auto streaming = [&b](uint8_t iface, uint8_t endpoint, const std::vector<Uac1Alt>& alts) {
    b.add({0x09, 0x04, iface, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00});
    uint8_t number = 1;
    for (const Uac1Alt& alt : alts) {
      const uint8_t endpoints = alt.syncAddress != 0 ? 2 : 1;
      b.add({0x09, 0x04, iface, number++, endpoints, 0x01, 0x02, 0x00, 0x00});
      b.add({0x07, 0x24, 0x01, 0x01, 0x01, static_cast<uint8_t>(alt.formatTag & 0xff),
             static_cast<uint8_t>(alt.formatTag >> 8)});
      b.add({static_cast<uint8_t>(8 + 3 * alt.rates.size()), 0x24, 0x02, 0x01, alt.channels,
             alt.subslot, alt.bits, static_cast<uint8_t>(alt.rates.size())});
      for (uint32_t rate : alt.rates)
        b.add({static_cast<uint8_t>(rate & 0xff), static_cast<uint8_t>((rate >> 8) & 0xff),
               static_cast<uint8_t>((rate >> 16) & 0xff)});
      b.add({0x09, 0x05, endpoint, alt.attributes, static_cast<uint8_t>(alt.maxPacket & 0xff),
             static_cast<uint8_t>(alt.maxPacket >> 8), alt.interval, 0x00, alt.syncAddress});
      b.add({0x07, 0x25, 0x01, static_cast<uint8_t>(alt.rateControl ? 0x01 : 0x00), 0x00, 0x00,
             0x00});
      if (alt.syncAddress != 0)
        b.add({0x09, 0x05, alt.syncAddress, 0x01, 0x03, 0x00, 0x01, 0x05, 0x00});
    }
  };
  streaming(1, 0x01, playback);
  streaming(2, 0x82, capture);
  ConfigTree tree;
  EXPECT_TRUE(parseConfig(b.bytes.data(), b.bytes.size(), tree));
  return tree;
}

// Records every request; answers GET requests from a script.
struct FakePort : ControlPort {
  struct Call {
    bool isSetInterface = false;
    int number = 0;  // the interface
    int alt = 0;
    CtrlRequest request;
    // A class request that reads or writes a control's current value.
    bool reads() const { return !isSetInterface && (request.bmRequestType & 0x80) != 0; }
    bool writes() const { return !isSetInterface && (request.bmRequestType & 0x80) == 0; }
  };
  std::vector<Call> calls;
  uint32_t clockRate = 48000;     // what a clock's rate reads back as
  bool rateReadable = true;
  bool rateSettable = true;       // SET_CUR succeeds and takes effect
  uint8_t selectorPin = 1;
  std::vector<uint8_t> ranges;    // what a read of RANGE answers; empty: a stall

  bool control(const CtrlRequest& r, std::vector<uint8_t>& response) override {
    Call call;
    call.request = r;
    calls.push_back(call);
    response.clear();
    const bool in = (r.bmRequestType & 0x80) != 0;
    const bool toInterface = (r.bmRequestType & 0x1f) == 0x01;
    if (!in) {
      if (!rateSettable) return false;
      if (toInterface && r.wLength == 4)
        clockRate = static_cast<uint32_t>(r.data[0]) | (static_cast<uint32_t>(r.data[1]) << 8) |
                    (static_cast<uint32_t>(r.data[2]) << 16) |
                    (static_cast<uint32_t>(r.data[3]) << 24);
      return true;
    }
    if (r.bRequest == uac::kUac2Range) {
      response = ranges;
      return !ranges.empty();
    }
    if (r.wLength == 1) {  // clock selector
      response = {selectorPin};
      return true;
    }
    if (!rateReadable) return false;
    response = {static_cast<uint8_t>(clockRate & 0xff),
                static_cast<uint8_t>((clockRate >> 8) & 0xff),
                static_cast<uint8_t>((clockRate >> 16) & 0xff),
                static_cast<uint8_t>((clockRate >> 24) & 0xff)};
    return true;
  }
  bool setInterface(int number, int alt) override {
    Call call;
    call.isSetInterface = true;
    call.number = number;
    call.alt = alt;
    calls.push_back(call);
    return true;
  }
};

StreamConfig plan(const ConfigTree& tree, UsbSpeed speed, uint32_t rate) {
  StreamConfig config;
  std::string error;
  EXPECT_TRUE(planStream(tree, speed, rate, config, error)) << error;
  return config;
}

std::string refusal(const ConfigTree& tree, UsbSpeed speed, uint32_t rate) {
  StreamConfig config;
  std::string error;
  EXPECT_FALSE(planStream(tree, speed, rate, config, error));
  return error;
}

TEST(StreamPlan, PolarGo) {
  const ConfigTree tree = fixture("polargo-highspeed.bin");
  const StreamConfig c = plan(tree, UsbSpeed::high, 48000);
  EXPECT_EQ(c.uac, UacVersion::uac2);
  // Its audio function's AudioControl interface, not the DFU interface
  // before it or the MIDI function's after.
  EXPECT_EQ(c.controlInterface, 1);
  EXPECT_EQ(c.playbackEndpoint, 0x02);
  EXPECT_EQ(c.playback.channels, 2);
  EXPECT_EQ(c.playback.subslotBytes, 3);
  EXPECT_EQ(c.playbackPacketsPerMs, 8);
  EXPECT_FALSE(c.playbackSynchronous);
  EXPECT_EQ(c.feedbackEndpoint, 0x82);
  EXPECT_EQ(c.feedbackBytes, 4);
  EXPECT_EQ(c.captureEndpoint, 0x81);
  EXPECT_EQ(c.capture.channels, 4);
  EXPECT_EQ(c.capturePacketsPerMs, 8);
  // Both terminals name selector 1, whose one input is source 2.
  EXPECT_EQ(c.playbackClock.selectorId, 1);
  ASSERT_EQ(c.playbackClock.sources, 1);
  EXPECT_EQ(c.playbackClock.sourceIds[0], 2);
  EXPECT_TRUE(c.playbackClock.settable[0]);
  EXPECT_TRUE(c.captureClock == c.playbackClock);

  // 96 kHz fits its packets exactly; 44.1 kHz does not make whole packets.
  EXPECT_EQ(plan(tree, UsbSpeed::high, 96000).sampleRate, 96000u);
  EXPECT_NE(refusal(tree, UsbSpeed::high, 44100).find("sample rate"), std::string::npos);
  EXPECT_EQ(streamableRates(tree, UsbSpeed::high, {44100, 48000, 96000}),
            (std::vector<uint32_t>{48000, 96000}));
  EXPECT_EQ(likelySpeed(tree), UsbSpeed::high);
}

TEST(StreamPlan, Evo8TakesThe24BitAltsettings) {
  const StreamConfig c = plan(fixture("evo8-highspeed.bin"), UsbSpeed::high, 48000);
  EXPECT_EQ(c.playback.channels, 6);
  EXPECT_EQ(c.playback.subslotBytes, 4);
  EXPECT_EQ(c.playback.bitResolution, 24);
  EXPECT_EQ(c.playbackAltsetting, 1);
  EXPECT_EQ(c.capture.channels, 6);
  EXPECT_EQ(c.feedbackEndpoint, 0x81);
  EXPECT_EQ(c.captureEndpoint, 0x82);
  EXPECT_EQ(c.playbackClock.selectorId, 40);
  EXPECT_EQ(c.playbackClock.sourceIds[0], 41);
}

TEST(StreamPlan, Ams22) {
  const StreamConfig c = plan(fixture("ams22-highspeed.bin"), UsbSpeed::high, 48000);
  EXPECT_EQ(c.uac, UacVersion::uac2);
  EXPECT_EQ(c.controlInterface, 0);
  EXPECT_NE(c.feedbackEndpoint, 0);
  EXPECT_GE(c.playbackClock.sources, 1);
}

TEST(StreamPlan, PrefersTheDeepestFormatThenTheFirstListed) {
  Uac1Alt sixteen;
  Uac1Alt twentyFour;
  twentyFour.subslot = 3;
  twentyFour.bits = 24;
  twentyFour.maxPacket = 300;
  const ConfigTree tree = uac1Device({sixteen, twentyFour, twentyFour}, {sixteen});
  const StreamConfig c = plan(tree, UsbSpeed::full, 48000);
  EXPECT_EQ(c.playbackAltsetting, 2);
  EXPECT_EQ(c.playback.subslotBytes, 3);
  EXPECT_EQ(c.captureAltsetting, 1);
  EXPECT_EQ(c.capture.subslotBytes, 2);  // 16-bit where that is all there is
}

TEST(StreamPlan, FullSpeedUac1) {
  Uac1Alt out;
  out.rates = {44100, 48000};
  out.syncAddress = 0x81;
  Uac1Alt in;
  in.rateControl = false;
  const ConfigTree tree = uac1Device({out}, {in});
  EXPECT_EQ(likelySpeed(tree), UsbSpeed::full);
  const StreamConfig c = plan(tree, UsbSpeed::full, 48000);
  EXPECT_EQ(c.uac, UacVersion::uac1);
  EXPECT_EQ(c.speed, UsbSpeed::full);
  EXPECT_EQ(c.playbackPacketsPerMs, 1);
  EXPECT_EQ(c.capturePacketsPerMs, 1);
  EXPECT_EQ(c.playbackEndpoint, 0x01);
  EXPECT_EQ(c.captureEndpoint, 0x82);
  // The endpoint the data endpoint names carries its feedback, 10.14.
  EXPECT_EQ(c.feedbackEndpoint, 0x81);
  EXPECT_EQ(c.feedbackBytes, 3);
  EXPECT_DOUBLE_EQ(c.feedbackNominal(), 48.0);
  EXPECT_TRUE(c.playbackRateControl);
  EXPECT_FALSE(c.playbackSingleRate);
  EXPECT_FALSE(c.captureRateControl);
  EXPECT_TRUE(c.captureSingleRate);
}

TEST(StreamPlan, PacketCadenceFollowsSpeedAndInterval) {
  Uac1Alt alt;
  alt.interval = 4;  // every 8 microframes: 1 ms
  const ConfigTree tree = uac1Device({alt}, {alt});
  const StreamConfig c = plan(tree, UsbSpeed::high, 48000);
  EXPECT_EQ(c.playbackPacketsPerMs, 1);
  EXPECT_DOUBLE_EQ(c.feedbackNominal(), 6.0);  // still per microframe

  alt.interval = 2;
  EXPECT_EQ(plan(uac1Device({alt}, {alt}), UsbSpeed::high, 48000).capturePacketsPerMs, 4);
  // Longer than the stream's 1 ms URBs.
  alt.interval = 5;
  EXPECT_NE(refusal(uac1Device({alt}, {alt}), UsbSpeed::high, 48000).find("interval"),
            std::string::npos);
  alt.interval = 2;
  EXPECT_NE(refusal(uac1Device({alt}, {alt}), UsbSpeed::full, 48000).find("interval"),
            std::string::npos);
}

TEST(StreamPlan, RefusesWhatItCannotStream) {
  Uac1Alt fine;
  Uac1Alt eightBit;
  eightBit.subslot = 1;
  eightBit.bits = 8;
  EXPECT_NE(refusal(uac1Device({eightBit}, {fine}), UsbSpeed::full, 48000).find("playback"),
            std::string::npos);
  Uac1Alt compressed;
  compressed.formatTag = 0x1001;  // MPEG
  EXPECT_NE(refusal(uac1Device({fine}, {compressed}), UsbSpeed::full, 48000).find("capture"),
            std::string::npos);
  // 49 stereo 16-bit frames do not fit a 192-byte packet.
  Uac1Alt tight;
  tight.maxPacket = 192;
  EXPECT_NE(refusal(uac1Device({tight}, {fine}), UsbSpeed::full, 48000).find("packets"),
            std::string::npos);
  // A synchronous endpoint never sends the extra frame, so there it fits;
  // and capture only has to hold the nominal packet.
  tight.attributes = 0x0D;
  EXPECT_TRUE(plan(uac1Device({tight}, {fine}), UsbSpeed::full, 48000).playbackSynchronous);
  Uac1Alt tightIn;
  tightIn.maxPacket = 192;
  plan(uac1Device({fine}, {tightIn}), UsbSpeed::full, 48000);
  // No stream at the rate.
  EXPECT_NE(refusal(uac1Device({fine}, {fine}), UsbSpeed::full, 96000).find("sample rate"),
            std::string::npos);
  // Nothing to stream at all.
  ConfigTree empty;
  EXPECT_FALSE(refusal(empty, UsbSpeed::high, 48000).empty());
}

TEST(StartDevice, Uac2SetsTheClockThenSelectsTheAltsettings) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 96000);
  FakePort port;
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  ASSERT_EQ(port.calls.size(), 6u);
  // Both streams stopped; the clock read and set; both streams started.
  EXPECT_TRUE(port.calls[0].isSetInterface);
  EXPECT_EQ(port.calls[0].alt, 0);
  EXPECT_TRUE(port.calls[1].isSetInterface);
  EXPECT_EQ(port.calls[1].alt, 0);
  EXPECT_TRUE(port.calls[2].reads());
  EXPECT_TRUE(port.calls[3].writes());
  EXPECT_EQ(port.calls[3].request.wIndex, (2 << 8) | 1);  // source 2, interface 1
  EXPECT_EQ(port.calls[4].number, c.playbackInterface);
  EXPECT_EQ(port.calls[4].alt, c.playbackAltsetting);
  EXPECT_EQ(port.calls[5].number, c.captureInterface);
  EXPECT_EQ(port.calls[5].alt, c.captureAltsetting);
  EXPECT_EQ(port.clockRate, 96000u);
}

TEST(StartDevice, Uac2LeavesAClockAlreadyAtTheRateAlone) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  FakePort port;  // at 48 kHz
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  ASSERT_EQ(port.calls.size(), 5u);
  EXPECT_TRUE(port.calls[2].reads());
  for (const auto& call : port.calls)
    EXPECT_FALSE(call.writes());
}

TEST(StartDevice, Uac2SetsAClockItCannotRead) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  FakePort port;
  port.rateReadable = false;
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  ASSERT_EQ(port.calls.size(), 6u);
  EXPECT_TRUE(port.calls[2].reads());
  EXPECT_TRUE(port.calls[3].writes());
  EXPECT_TRUE(port.calls[4].isSetInterface);
}

TEST(StartDevice, Uac2RefusesAClockAtAnotherRate) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 96000);
  FakePort port;
  port.rateSettable = false;  // stays at 48 kHz
  std::string error;
  EXPECT_FALSE(startDevice(port, c, error));
  EXPECT_NE(error.find("48000"), std::string::npos);
  // No altsetting is selected once the rate is refused.
  for (const auto& call : port.calls) EXPECT_TRUE(!call.isSetInterface || call.alt == 0);

  // Neither settable nor readable: refused as well.
  port = FakePort{};
  port.rateSettable = false;
  port.rateReadable = false;
  EXPECT_FALSE(startDevice(port, c, error));
}

TEST(StartDevice, Uac2ReadOnlyClockPassesAtItsOwnRate) {
  StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  c.playbackClock.settable[0] = false;
  c.captureClock = c.playbackClock;
  FakePort port;
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  for (const auto& call : port.calls)
    EXPECT_FALSE(call.writes());
  port.clockRate = 44100;
  EXPECT_FALSE(startDevice(port, c, error));
}

TEST(StartDevice, Uac2SetsTheSourceTheSelectorHasChosen) {
  StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  c.playbackClock.sources = 2;
  c.playbackClock.sourceIds[1] = 9;
  c.playbackClock.settable[1] = true;
  c.captureClock = c.playbackClock;
  FakePort port;
  port.selectorPin = 2;
  port.clockRate = 44100;  // so that there is something to set
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  bool setOnNine = false;
  for (const auto& call : port.calls)
    if (call.writes())
      setOnNine = (call.request.wIndex >> 8) == 9;
  EXPECT_TRUE(setOnNine);
}

std::vector<uint8_t> rangeBlock(std::initializer_list<std::array<uint32_t, 3>> triplets) {
  std::vector<uint8_t> bytes = {static_cast<uint8_t>(triplets.size()), 0};
  for (const auto& triplet : triplets)
    for (uint32_t value : triplet)
      for (int shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<uint8_t>(value >> shift));
  return bytes;
}

TEST(ClockRates, ComeFromTheClockSourcesRanges) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  const std::vector<uint32_t> candidates = {48000, 96000};
  FakePort port;
  // Discrete rates, as most interfaces list them.
  port.ranges = rangeBlock({{44100, 44100, 0}, {48000, 48000, 0}});
  EXPECT_EQ(clockRates(port, c, candidates), (std::vector<uint32_t>{48000}));
  ASSERT_FALSE(port.calls.empty());
  EXPECT_EQ(port.calls.back().request.wIndex, (2 << 8) | 1);  // source 2, interface 1
  // A continuous range, and one in steps that 96 kHz is on.
  port.ranges = rangeBlock({{8000, 192000, 1}});
  EXPECT_EQ(clockRates(port, c, candidates), candidates);
  port.ranges = rangeBlock({{48000, 192000, 48000}});
  EXPECT_EQ(clockRates(port, c, candidates), candidates);
  port.ranges = rangeBlock({{44100, 176400, 44100}});
  // No answer, or one that names none of them, rules nothing out.
  EXPECT_EQ(clockRates(port, c, candidates), candidates);
  port.ranges.clear();
  EXPECT_EQ(clockRates(port, c, candidates), candidates);
  port.ranges = {0x01, 0x00, 0x80};  // cut short
  EXPECT_EQ(clockRates(port, c, candidates), candidates);
}

TEST(StreamPlan, HoldsTheControlAndStreamingInterfaces) {
  const StreamConfig c = plan(fixture("polargo-highspeed.bin"), UsbSpeed::high, 48000);
  EXPECT_EQ(streamInterfaces(c),
            (std::vector<int>{1, c.playbackInterface, c.captureInterface}));
}

TEST(StartDevice, Uac1SelectsTheAltsettingsThenSetsEachEndpoint) {
  Uac1Alt alt;
  alt.rates = {44100, 48000};
  const StreamConfig c = plan(uac1Device({alt}, {alt}), UsbSpeed::full, 48000);
  FakePort port;
  std::string error;
  ASSERT_TRUE(startDevice(port, c, error)) << error;
  ASSERT_EQ(port.calls.size(), 6u);
  EXPECT_EQ(port.calls[2].alt, 1);
  EXPECT_EQ(port.calls[3].alt, 1);
  EXPECT_EQ(port.calls[4].request.wIndex, 0x01);  // the playback endpoint
  EXPECT_EQ(port.calls[5].request.wIndex, 0x82);  // the capture endpoint
  EXPECT_EQ(port.calls[5].request.wLength, 3);

  // A refusal matters only where the altsetting has another rate to be at.
  port = FakePort{};
  port.rateSettable = false;
  EXPECT_FALSE(startDevice(port, c, error));
  alt.rates = {48000};
  const StreamConfig single = plan(uac1Device({alt}, {alt}), UsbSpeed::full, 48000);
  EXPECT_TRUE(startDevice(port, single, error)) << error;
  // And an endpoint with no rate control is not asked.
  alt.rateControl = false;
  const StreamConfig fixed = plan(uac1Device({alt}, {alt}), UsbSpeed::full, 48000);
  port = FakePort{};
  ASSERT_TRUE(startDevice(port, fixed, error));
  EXPECT_EQ(port.calls.size(), 4u);
}

}  // namespace
}  // namespace t3k::usb
