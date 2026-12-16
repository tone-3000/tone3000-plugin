// UAC descriptor and entity-graph parsing: hand-built blobs for each
// layout the parser reads, and the descriptors of real interfaces saved
// under fixtures/.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "UacDescriptors.h"
#include "gtest/gtest.h"

namespace t3k::usb {
namespace {

struct Blob {
  std::vector<uint8_t> bytes;
  void add(std::initializer_list<uint8_t> b) { bytes.insert(bytes.end(), b); }
  void u16(uint16_t v) {
    bytes.push_back(static_cast<uint8_t>(v & 0xff));
    bytes.push_back(static_cast<uint8_t>(v >> 8));
  }
};

// A UAC2 configuration shaped like the AMS-22 dump (4 interfaces: AC,
// AS playback, AS capture, MIDI). Descriptor layouts follow USB Audio 2.0
// chapter 4; lengths are what the parser is allowed to rely on.
Blob makeUac2Config() {
  Blob b;
  b.add({0x09, 0x02, 0x00, 0x00, 0x04, 0x01, 0x00, 0x80, 0xFA});  // config, 500 mA
  // Interface 0: AudioControl, UAC2 protocol 0x20.
  b.add({0x09, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x20, 0x00});
  // AC header (bcdADC 2.00, wTotalLength patched below, category 0x04).
  b.add({0x09, 0x24, 0x01, 0x00, 0x02, 0x04, 0x00, 0x00, 0x00});
  // Clock source id 1: internal fixed, frequency control present.
  b.add({0x08, 0x24, 0x0A, 0x01, 0x01, 0x03, 0x00, 0x00});
  // Input terminal id 2 (USB streaming), 2 ch.
  b.add({0x10, 0x24, 0x02, 0x02, 0x01, 0x01, 0x00, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00});
  // Output terminal id 3 (speaker), source 6.
  b.add({0x0C, 0x24, 0x03, 0x03, 0x03, 0x02, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00});
  // Input terminal id 4 (microphone), 2 ch.
  b.add({0x10, 0x24, 0x02, 0x04, 0x02, 0x01, 0x00, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00});
  // Output terminal id 5 (USB streaming), source 4.
  b.add({0x0C, 0x24, 0x03, 0x05, 0x01, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00});
  // Feature unit id 6, source 2, master + 2 ch controls (4 bytes each).
  b.add({0x12, 0x24, 0x06, 0x06, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00});

  // Interface 1: AudioStreaming playback. alt0 = zero bandwidth.
  b.add({0x09, 0x04, 0x01, 0x00, 0x00, 0x01, 0x02, 0x20, 0x00});
  // alt1: two endpoints.
  b.add({0x09, 0x04, 0x01, 0x01, 0x02, 0x01, 0x02, 0x20, 0x00});
  b.add({0x07, 0x24, 0x01, 0x02, 0x01, 0x01, 0x00});  // AS general: terminal 2, PCM
  // UAC2 Type I (AMS-22 form, 6 bytes): bFormatType, bSubslotSize,
  // bBitResolution. No channels field (they live on the terminal).
  b.add({0x06, 0x24, 0x02, 0x01, 0x03, 0x18});
  b.add({0x09, 0x05, 0x02, 0x05, 0x68, 0x00, 0x01, 0x00, 0x00});  // ep 0x02 isoc async
  b.add({0x07, 0x25, 0x01, 0x00, 0x00, 0x00, 0x00});              // CS endpoint
  b.add({0x09, 0x05, 0x82, 0x11, 0x04, 0x00, 0x04, 0x00, 0x00});  // ep 0x82 feedback

  // Interface 2: AudioStreaming capture. alt0 = zero bandwidth.
  b.add({0x09, 0x04, 0x02, 0x00, 0x00, 0x01, 0x02, 0x20, 0x00});
  b.add({0x09, 0x04, 0x02, 0x01, 0x01, 0x01, 0x02, 0x20, 0x00});
  b.add({0x07, 0x24, 0x01, 0x05, 0x01, 0x01, 0x00});  // AS general: terminal 5
  b.add({0x06, 0x24, 0x02, 0x01, 0x03, 0x18});
  b.add({0x09, 0x05, 0x81, 0x05, 0x68, 0x00, 0x01, 0x00, 0x00});  // ep 0x81 isoc data

  // Interface 3: MIDIStreaming (bulk). Out of scope; must be ignored.
  b.add({0x09, 0x04, 0x03, 0x00, 0x02, 0x01, 0x03, 0x00, 0x00});
  b.add({0x09, 0x05, 0x03, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00});
  b.add({0x09, 0x05, 0x84, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00});

  // Patch wTotalLength of the configuration (bytes 2..3).
  const uint16_t total = static_cast<uint16_t>(b.bytes.size());
  b.bytes[2] = static_cast<uint8_t>(total & 0xff);
  b.bytes[3] = static_cast<uint8_t>(total >> 8);
  return b;
}

// A UAC1 configuration: one streaming interface with per-altsetting rates.
Blob makeUac1Config() {
  Blob b;
  b.add({0x09, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32});
  b.add({0x09, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00});  // AC, protocol 0
  b.add({0x09, 0x24, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00});  // UAC1 AC header
  b.add({0x0C, 0x24, 0x02, 0x01, 0x01, 0x01, 0x00, 0x02, 0x03, 0x00, 0x00,
         0x00});  // IT 1
  b.add({0x09, 0x24, 0x03, 0x02, 0x03, 0x02, 0x00, 0x01, 0x00});  // OT 2 <- IT 1

  // Interface 1: AudioStreaming, capture-ish direction for simplicity.
  b.add({0x09, 0x04, 0x01, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00});  // alt0
  // alt1: 44.1/48 kHz.
  b.add({0x09, 0x04, 0x01, 0x01, 0x01, 0x01, 0x02, 0x00, 0x00});
  b.add({0x07, 0x24, 0x01, 0x02, 0x01, 0x01, 0x00});  // AS general: terminal 2
  b.add({0x0E, 0x24, 0x02, 0x01, 0x02, 0x03, 0x18, 0x02, 0x44, 0xAC, 0x00, 0x80,
         0xBB, 0x00});  // Type I: 2 rates
  b.add({0x09, 0x05, 0x81, 0x05, 0x68, 0x00, 0x01, 0x00, 0x00});

  const uint16_t total = static_cast<uint16_t>(b.bytes.size());
  b.bytes[2] = static_cast<uint8_t>(total & 0xff);
  b.bytes[3] = static_cast<uint8_t>(total >> 8);
  return b;
}

TEST(UacDescriptors, Uac2TreeStructure) {
  const Blob b = makeUac2Config();
  ConfigTree tree;
  ASSERT_TRUE(parseConfig(b.bytes.data(), b.bytes.size(), tree));
  EXPECT_EQ(tree.uacVersion(), UacVersion::uac2);
  EXPECT_EQ(tree.altSettings.size(), 6u);  // AC + 2x2 AS + MIDI
  EXPECT_EQ(tree.streamingAlts(true).size(), 1u);
  EXPECT_EQ(tree.streamingAlts(false).size(), 1u);
}

TEST(UacDescriptors, Uac2EntityGraph) {
  const Blob b = makeUac2Config();
  ConfigTree tree;
  ASSERT_TRUE(parseConfig(b.bytes.data(), b.bytes.size(), tree));
  const Entity* clock = tree.entity(0, 1);
  ASSERT_NE(clock, nullptr);
  EXPECT_EQ(clock->kind, Entity::Kind::clockSource);
  EXPECT_TRUE(clock->clockFrequencyControl);
  bool sawIn2 = false, sawOut3 = false, sawFeature6 = false;
  for (const Entity& e : tree.entities) {
    if (e.kind == Entity::Kind::inputTerminal && e.id == 2) {
      sawIn2 = true;
    }
    if (e.kind == Entity::Kind::outputTerminal && e.id == 3) {
      sawOut3 = true;
      EXPECT_EQ(e.sourceId, 6);
    }
    if (e.kind == Entity::Kind::featureUnit && e.id == 6) sawFeature6 = true;
  }
  EXPECT_TRUE(sawIn2);
  EXPECT_TRUE(sawOut3);
  EXPECT_TRUE(sawFeature6);
}

TEST(UacDescriptors, Uac2FormatAndEndpoints) {
  const Blob b = makeUac2Config();
  ConfigTree tree;
  ASSERT_TRUE(parseConfig(b.bytes.data(), b.bytes.size(), tree));
  const AltSetting* play = tree.streamingAlts(true)[0];
  EXPECT_EQ(play->altSetting, 1);
  EXPECT_EQ(play->format.channels, 2);  // resolved from the input terminal
  EXPECT_EQ(play->format.subslotBytes, 3);
  EXPECT_EQ(play->format.bitResolution, 24);
  ASSERT_NE(play->dataEndpoint(), nullptr);
  EXPECT_EQ(play->dataEndpoint()->address, 0x02);
  EXPECT_EQ(play->dataEndpoint()->maxPacketSize, 104);
  EXPECT_TRUE(play->dataEndpoint()->isIsochronous());

  // Explicit feedback on playback, none on capture.
  const EndpointInfo* fb = play->feedbackEndpoint();
  ASSERT_NE(fb, nullptr);
  EXPECT_EQ(fb->address, 0x82);
  EXPECT_TRUE(fb->isFeedback());
  EXPECT_EQ(tree.streamingAlts(false)[0]->feedbackEndpoint(), nullptr);
}

TEST(UacDescriptors, Uac1ListsItsRates) {
  const Blob b = makeUac1Config();
  ConfigTree tree;
  ASSERT_TRUE(parseConfig(b.bytes.data(), b.bytes.size(), tree));
  EXPECT_EQ(tree.uacVersion(), UacVersion::uac1);
  ASSERT_EQ(tree.streamingAlts(false).size(), 1u);
  const AltSetting* alt = tree.streamingAlts(false)[0];
  EXPECT_EQ(alt->format.channels, 2);
  ASSERT_EQ(alt->format.sampleRates.size(), 2u);
  EXPECT_EQ(alt->format.sampleRates[0], 44100u);
  EXPECT_EQ(alt->format.sampleRates[1], 48000u);
  EXPECT_EQ(alt->feedbackEndpoint(), nullptr);
}

TEST(UacDescriptors, RealAms22Fixture) {
  // The Zoom AMS-22's descriptors, as read on a Galaxy Tab S10 FE.
  FILE* f = std::fopen(T3K_USB_TEST_FIXTURES_DIR "/ams22-highspeed.bin", "rb");
  ASSERT_NE(f, nullptr) << "fixture missing";
  std::vector<uint8_t> raw(4096);
  const size_t len = std::fread(raw.data(), 1, raw.size(), f);
  std::fclose(f);
  ASSERT_EQ(len, 336u);

  ConfigTree tree;
  ASSERT_TRUE(parseConfig(raw.data(), len, tree));
  EXPECT_EQ(tree.uacVersion(), UacVersion::uac2);

  // The rate knob: programmable clock source id 40 (0x28) with the SAM_FREQ
  // control, wired into the terminals as their bCSourceID.
  const Entity* clock = tree.entity(0, 40);
  ASSERT_NE(clock, nullptr);
  EXPECT_EQ(clock->kind, Entity::Kind::clockSource);
  EXPECT_TRUE(clock->clockFrequencyControl);
  for (const Entity& e : tree.entities) {
    if (e.kind == Entity::Kind::inputTerminal || e.kind == Entity::Kind::outputTerminal) {
      EXPECT_EQ(e.cSourceId, 40) << "terminal " << int(e.id);
    }
  }

  // Playback: data 0x02 out plus explicit isoc feedback 0x82; capture: 0x81.
  const AltSetting* play = tree.streamingAlts(true)[0];
  EXPECT_EQ(play->interfaceNumber, 1);
  EXPECT_EQ(play->dataEndpoint()->address, 0x02);
  ASSERT_NE(play->feedbackEndpoint(), nullptr);
  EXPECT_EQ(play->feedbackEndpoint()->address, 0x82);
  const AltSetting* cap = tree.streamingAlts(false)[0];
  EXPECT_EQ(cap->feedbackEndpoint(), nullptr);
  EXPECT_EQ(cap->interfaceNumber, 2);
  EXPECT_EQ(cap->dataEndpoint()->address, 0x81);

  // 24-bit in 4-byte slots.
  EXPECT_EQ(play->format.subslotBytes, 4);
  EXPECT_EQ(play->format.bitResolution, 24);
  EXPECT_EQ(cap->format.subslotBytes, 4);
  EXPECT_EQ(cap->format.bitResolution, 24);

  // AS general terminal links: playback feeds terminal 2 (USB streaming in),
  // capture drains terminal 21 (USB streaming out).
  EXPECT_EQ(play->terminalLink, 2);
  EXPECT_EQ(cap->terminalLink, 21);

  // The extra AC block (iface 3) and MIDI (iface 4) parse without becoming
  // streams.
  EXPECT_EQ(tree.streamingAlts(true).size(), 1u);
  EXPECT_EQ(tree.streamingAlts(false).size(), 1u);
}

TEST(UacDescriptors, RealEvo8Fixture) {
  // The Audient EVO8's descriptors. 6-in/6-out UAC2, explicit feedback,
  // clock selector 40 -> programmable source 41, playback alts 24-bit
  // (subslot 4) then 16-bit.
  FILE* f = std::fopen(T3K_USB_TEST_FIXTURES_DIR "/evo8-highspeed.bin", "rb");
  ASSERT_NE(f, nullptr) << "fixture missing";
  std::vector<uint8_t> raw(4096);
  const size_t len = std::fread(raw.data(), 1, raw.size(), f);
  std::fclose(f);
  ASSERT_EQ(len, 996u);

  ConfigTree tree;
  ASSERT_TRUE(parseConfig(raw.data(), len, tree));
  EXPECT_EQ(tree.uacVersion(), UacVersion::uac2);

  const Entity* clock = tree.entity(0, 41);
  ASSERT_NE(clock, nullptr);
  EXPECT_EQ(clock->kind, Entity::Kind::clockSource);
  EXPECT_TRUE(clock->clockFrequencyControl);

  const auto plays = tree.streamingAlts(true);
  ASSERT_FALSE(plays.empty());
  EXPECT_EQ(plays[0]->format.channels, 6);
  EXPECT_EQ(plays[0]->format.subslotBytes, 4);
  EXPECT_EQ(plays[0]->format.bitResolution, 24);
  ASSERT_NE(plays[0]->feedbackEndpoint(), nullptr);
  EXPECT_EQ(plays[0]->feedbackEndpoint()->address, 0x81);

  const auto caps = tree.streamingAlts(false);
  ASSERT_FALSE(caps.empty());
  EXPECT_EQ(caps[0]->format.channels, 6);
  EXPECT_EQ(caps[0]->format.subslotBytes, 4);
  EXPECT_EQ(caps[0]->dataEndpoint()->address, 0x82);
}

TEST(UacDescriptors, RealPolarGoFixture) {
  // The Blackstar Polar Go (27d4:00c2) on a Galaxy Tab A9+. UAC2, async
  // playback with explicit feedback, 2 out / 4 in packed 24-bit, a clock
  // selector 1 -> internal source 2, and a second AudioControl interface
  // (UAC1 header) for its MIDI function. Capture streams OT 6 <- FU 7 <-
  // IT 5, whose 4 channels the AS header also states.
  FILE* f = std::fopen(T3K_USB_TEST_FIXTURES_DIR "/polargo-highspeed.bin", "rb");
  ASSERT_NE(f, nullptr) << "fixture missing";
  std::vector<uint8_t> raw(4096);
  const size_t len = std::fread(raw.data(), 1, raw.size(), f);
  std::fclose(f);
  ASSERT_EQ(len, 406u);

  ConfigTree tree;
  ASSERT_TRUE(parseConfig(raw.data(), len, tree));
  EXPECT_EQ(tree.uacVersion(), UacVersion::uac2);
  const Entity* clock = tree.entity(1, 2);
  ASSERT_NE(clock, nullptr);
  EXPECT_EQ(clock->kind, Entity::Kind::clockSource);
  EXPECT_TRUE(clock->clockSettable);

  ASSERT_FALSE(tree.streamingAlts(true).empty());
  const AltSetting* play = tree.streamingAlts(true)[0];
  EXPECT_EQ(play->format.channels, 2);
  EXPECT_EQ(play->format.subslotBytes, 3);
  EXPECT_EQ(play->format.bitResolution, 24);
  ASSERT_NE(play->dataEndpoint(), nullptr);
  EXPECT_EQ(play->dataEndpoint()->address, 0x02);
  ASSERT_NE(play->feedbackEndpoint(), nullptr);
  EXPECT_EQ(play->feedbackEndpoint()->address, 0x82);

  ASSERT_FALSE(tree.streamingAlts(false).empty());
  const AltSetting* cap = tree.streamingAlts(false)[0];
  EXPECT_EQ(cap->format.channels, 4);
  EXPECT_EQ(cap->format.subslotBytes, 3);
  ASSERT_NE(cap->dataEndpoint(), nullptr);
  EXPECT_EQ(cap->dataEndpoint()->address, 0x81);
}

TEST(UacDescriptors, TruncatedBlobsAreHandled) {
  ConfigTree tree;
  EXPECT_FALSE(parseConfig(nullptr, 0, tree));
  const uint8_t tiny[5] = {0x09, 0x02, 0x00, 0x00, 0x00};
  EXPECT_FALSE(parseConfig(tiny, sizeof(tiny), tree));
  // A blob whose tail is cut mid-descriptor parses the prefix without
  // crashing and reports success (the tree is partial but usable).
  const Blob b = makeUac2Config();
  ConfigTree partial;
  EXPECT_TRUE(parseConfig(b.bytes.data(), b.bytes.size() - 4, partial));
  EXPECT_FALSE(partial.altSettings.empty());
}

// The Polar Go: DFU on interface 0, then an audio function (control 1,
// streaming 2 and 3) and a MIDI function (control 4, MIDI streaming 5).
TEST(UacDescriptors, ListsTheAudioInterfaces) {
  FILE* f = std::fopen(T3K_USB_TEST_FIXTURES_DIR "/polargo-highspeed.bin", "rb");
  ASSERT_NE(f, nullptr) << "fixture missing";
  std::vector<uint8_t> raw(4096);
  const size_t len = std::fread(raw.data(), 1, raw.size(), f);
  std::fclose(f);
  ConfigTree tree;
  ASSERT_TRUE(parseConfig(raw.data(), len, tree));
  EXPECT_EQ(tree.audioInterfaces(), (std::vector<int>{1, 2, 3, 4, 5}));
  EXPECT_EQ(tree.audioInterfaces(/*controlOnly=*/true), (std::vector<int>{1, 4}));
}

}  // namespace
}  // namespace t3k::usb
