#include "CaptureChannels.h"

#include <gtest/gtest.h>

#include <limits>
#include <numeric>

namespace {
using namespace capturegrid;

void checkAnchors(const Grid& grid) {
  ASSERT_TRUE(grid.valid()) << grid.error;
  for (int i = 0; i < grid.count; ++i) {
    const auto weights = grid.weights(grid.position(i));
    for (int j = 0; j < maxCaptures; ++j)
      EXPECT_EQ(weights[j], i == j ? 1.0f : 0.0f);
  }
}

void checkBlend(const Grid& grid, const Settings& position) {
  const auto weights = grid.weights(position);
  EXPECT_NEAR(std::accumulate(weights.begin(), weights.end(), 0.0), 1.0, 1e-6);
  for (int i = 0; i < maxCaptures; ++i) {
    EXPECT_GE(weights[i], 0.0f);
    EXPECT_LE(weights[i], 1.0f);
    if (i >= grid.count)
      EXPECT_EQ(weights[i], 0.0f);
  }
}

TEST(CaptureGridTest, ExplicitSettingsPreservePanelValuesAndIdentity) {
  const auto d = detect("Atlas Ch2 Gain 2 Bass 4 Mid 5 Treble 6 Presence 3 Depth 4 Master 7.nam");
  EXPECT_FALSE(d.ambiguous);
  EXPECT_EQ(d.family, "atlas ch2");
  EXPECT_EQ(d.values, (Settings{0.2f, 0.4f, 0.5f, 0.6f, 0.3f, 0.4f, 0.7f}));
  const auto other = detect("ATLAS_CH2_Drive=20%_Bass4_Mids:50/100_Treble6/10_"
                            "Pres3_Resonance4_Master Volume 7.NAM");
  EXPECT_FALSE(other.ambiguous);
  EXPECT_EQ(other.family, d.family);
  EXPECT_EQ(other.values, d.values);
  EXPECT_FLOAT_EQ(detect("Gain 0.5").values[0], 0.05f);
  EXPECT_FLOAT_EQ(detect("Gain 7,5").values[0], 0.75f);
  EXPECT_EQ(detect("Marshall JCM800 2203 Ch1 M1 B2 SM57 48k").values, unknown());
  EXPECT_EQ(detect("Ampeg SVT-3 Pro 8x10").values, unknown());
  checkAnchors(infer({"Ampeg SVT Gain 2 8x10", "Ampeg SVT Gain 6 8x10"}));
}

TEST(CaptureGridTest, PedalCaptionsFollowMeasuredControlsAndKeepExistingSlotIds) {
  const std::vector<std::string> pedal{"OD Drive2 Tone5 Level50%", "OD Drive8 Tone2 Level7"};
  const auto knobs = controlLabels(pedal);
  EXPECT_EQ(knobs[0], "Drive");
  EXPECT_EQ(knobs[1], "Tone");
  EXPECT_EQ(knobs[6], "Level");
  const auto grid = infer(pedal);
  checkAnchors(grid);
  EXPECT_EQ(grid.values[1], (Settings{0.8f, 0.2f, -1, -1, -1, -1, 0.7f}));
  EXPECT_EQ(controlLabels({"Muff Sustain4 Tone7 Vol3"})[0], "Sustain");
  EXPECT_EQ(controlLabels({"RAT Dist5 Filter2 Volume3"})[2], "Filter");
  EXPECT_EQ(detect("Tone3000 Ch1 Gain4").family, "tone3000 ch1");
  EXPECT_EQ(detect("Bass4 Tone5").family, "tone5");
  EXPECT_FALSE(infer({"Bass4 Tone5", "Bass6 Tone8"}).valid());
  checkAnchors(infer({"Plexi Mix 57 Gain 2", "Plexi Mix 57 Gain 8"}));
  checkAnchors(infer({"JCM800 Vol 5 Master 3", "JCM800 Vol 5 Master 7"}));
  EXPECT_EQ(select({"Atlas Fuzz 5 Gain 2", "Atlas Fuzz 5 Gain 8"}, 0), (std::vector<int>{0, 1}));
  EXPECT_FALSE(infer({"RAT Gain2", "RAT Dist9"}).valid());
  EXPECT_FALSE(infer({"OD Bass2", "OD Tone9"}).valid());
  EXPECT_TRUE(infer({"OD Drive2", "OD Gain9"}).valid());
}

TEST(CaptureGridTest, OptionalChannelsInterpolateOnlyWithinTheSelectedChannel) {
  const std::vector<Capture> rows{{"Atlas Lead Gain2"}, {"Atlas Clean"}, {"Atlas Lead Gain6"},
                                  {"Atlas Dirty Bass2"}, {"Atlas Dirty Bass8"}};
  const auto bank = buildBank(rows, {"Lead", "Clean", "LEAD", "Dirty", "Dirty"}, false);
  ASSERT_TRUE(bank.valid()) << bank.error;
  EXPECT_EQ(bank.groups, 3);
  EXPECT_EQ(bank.groupFor(2), 0);
  EXPECT_EQ(bank.groupFor(4), 2);
  EXPECT_EQ(bank.groupFor(5), -1);
  EXPECT_EQ(bank.weights(0, {0.25f}), (Weights{0.75f, 0, 0.25f}));
  EXPECT_EQ(bank.weights(1, {}), (Weights{0, 1}));
  EXPECT_EQ(bank.weights(2, {1, 0.5f}), (Weights{0, 0, 0, 0.5f, 0.5f}));
  EXPECT_EQ(bank.weights(-1, {}), Weights{});
  EXPECT_EQ(bank.weights(3, {}), Weights{});
  EXPECT_FALSE(buildBank(rows, {"", "", "", "", ""}, false).valid());
}

TEST(CaptureGridTest, ChannelSuggestionsKeepRigIdentityAndReserveRoomForOtherSounds) {
  std::vector<std::string> names{"A Clean Gain1", "A Clean Gain2", "A Clean Gain3", "A Clean Gain4",
                                "A Clean Gain5", "A Clean Gain6", "B Dirty", "A Dirty 4x12",
                                "A Dirty", "A Crunch Gain9", "A Lead SM57", "A Lead"};
  const auto picked = selectChannels(names, 4);
  ASSERT_EQ(picked.size(), 6u);
  EXPECT_EQ(picked.front(), 4);
  std::vector<Capture> captures;
  std::vector<std::string> channels;
  for (int i : picked) {
    captures.push_back({names[i]});
    channels.push_back(channelName(names[i]));
  }
  const auto bank = buildBank(captures, channels, false);
  ASSERT_TRUE(bank.valid()) << bank.error;
  EXPECT_EQ(bank.groups, 4);
  EXPECT_TRUE(selectChannels({"A Lead Gain1", "A Lead Gain7"}, 1).empty());
  EXPECT_TRUE(selectChannels({"A Clean", "A Dirty SM57"}, 0).empty());
  EXPECT_TRUE(channelName("Lead Clean 4x12").empty());
  EXPECT_TRUE(channelName("Cleanser 800").empty());
  EXPECT_EQ(channelName("Atlas_Ch2_Gain5"), "Ch 2");
  EXPECT_EQ(channelName("Atlas Channel 1"), "Ch 1");
  const std::vector<std::string> pair{"A Clean Gain1", "A Clean Gain2", "A Clean Gain3", "A Clean Gain9",
                                      "A Lead Gain1", "A Lead Gain2", "A Lead Gain3", "A Lead Gain9"};
  EXPECT_EQ(selectChannels(pair, 0), (std::vector<int>{0, 4, 3, 7, 2, 6}));
}

TEST(CaptureGridTest, ChannelSetupRejectsPartialOrAmbiguousGroups) {
  const std::vector<Capture> rows{{"Stack A"}, {"Stack B"}};
  EXPECT_FALSE(buildBank(rows, {"Clean"}, true).valid());
  EXPECT_FALSE(buildBank(rows, {"", "B"}, true).valid());
  EXPECT_FALSE(buildBank(rows, {"A", ""}, true).valid());
  EXPECT_FALSE(buildBank(rows, {"Red", "red"}, true).valid());
  EXPECT_FALSE(buildBank(rows, {"Red", "Blue"}, false).valid());
  const auto custom = buildBank(rows, {"Red", "Blue"}, true);
  ASSERT_TRUE(custom.valid()) << custom.error;
  EXPECT_EQ(custom.weights(0, {}), (Weights{1}));
  EXPECT_EQ(custom.weights(1, {}), (Weights{0, 1}));
  EXPECT_FALSE(buildBank({{"A Clean"}, {"B Lead"}}, {"Clean", "Lead"}, false).valid());
  EXPECT_FALSE(buildBank({{"A Clean"}, {"A Lead"}, {"A Lead"}}, {"A", "B", "B"}, false).valid());
  auto bad = rows;
  bad[1].values[1] = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(buildBank(bad, {"Red", "Blue"}, true).valid());
}

TEST(CaptureGridTest, RejectsInconsistentOrAmbiguousMeasurements) {
  for (const auto* pair : {"Gain 2 Drive 4", "Gain 12", "Gain 130%", "Gain -2", "Gain 4 dB",
                           "Gain 4dB", "Gain 2/5", "Gain 2-4", "Gain 4:30", "Gain=high",
                           "Gain 3.2.1", "Gain 3e1", "Gain 3/1000"})
    EXPECT_TRUE(detect(pair).ambiguous) << pair;
  EXPECT_FALSE(infer({"Amp Clean Gain 2", "Amp Lead Gain 6"}).valid());
  EXPECT_FALSE(infer({"Amp Ch1 Gain 2", "Amp Ch2 Gain 6"}).valid());
  EXPECT_FALSE(infer({"SVT Gain 2 4x10", "SVT Gain 6 8x10"}).valid());
  EXPECT_FALSE(infer({"Amp Gain 2 IR_A", "Amp Gain 6 IR_B"}).valid());
  EXPECT_FALSE(infer({"Amp Gain 2 SM57", "Amp Gain 6 R121"}).valid());
  EXPECT_FALSE(infer({"Amp Gain 2", "Amp Gain 6 Bass 5"}).valid());
  EXPECT_FALSE(infer({"Amp Gain 2", "Amp Gain 20%", "Amp Gain 7"}).valid());
  EXPECT_FALSE(infer({"Amp 1", "Amp 2"}).valid());
  EXPECT_FALSE(infer({"Gain 2", "Gain 2"}).valid());
}

TEST(CaptureGridTest, AutomaticSelectionSpansPackAndIncludesCurrentCapture) {
  std::vector<std::string> names;
  for (int i = 0; i <= 10; ++i)
    names.push_back("5150 Red SM57 Gain " + std::to_string(i));
  names.insert(names.end(), {"5150 Blue SM57 Gain 6", "5150 Red SM57 Gain 8 Bass 4",
                             "5150 Red SM57 Gain 12", "5150 Red R121 Gain 7",
                             "5150 Red SM57 Gain 50%", "5150 Red SM57 Gain 6dB"});
  const auto indices = capturegrid::select(names, 5);
  ASSERT_EQ(indices.size(), static_cast<std::size_t>(maxCaptures));
  EXPECT_EQ(indices.front(), 0);
  EXPECT_EQ(indices.back(), 10);
  EXPECT_EQ(std::count(indices.begin(), indices.end(), 5), 1);
  std::vector<std::string> selected;
  for (const auto i : indices)
    selected.push_back(names[i]);
  checkAnchors(infer(selected));
  EXPECT_TRUE(capturegrid::select(names, 11).empty());
  EXPECT_TRUE(capturegrid::select(names, -1).empty());
  EXPECT_TRUE(capturegrid::select(names, 99).empty());
  EXPECT_TRUE(capturegrid::select({"Pack", "Pack Gain 5"}, 0).empty());
}

TEST(CaptureGridTest, NextMeasurementSeparatesDialsBeforeFillingOtherGaps) {
  // Gain is isolated by rows 0 and 1. Bass is never varied on its own.
  const auto grid = infer({"Amp Gain 2 Bass 2", "Amp Gain 5 Bass 2", "Amp Gain 8 Bass 6"});
  checkAnchors(grid);
  const auto next = suggest(grid);
  EXPECT_TRUE(next.linked);
  EXPECT_EQ(next.row, 0);
  EXPECT_EQ(next.axis, 1);
  EXPECT_FLOAT_EQ(next.value, 0.6f);

  const auto corner = infer({"Amp Gain 2 Bass 2", "Amp Gain 8 Bass 2", "Amp Gain 8 Bass 6"});
  const auto missing = suggest(corner);
  ASSERT_GE(missing.axis, 0);
  ASSERT_GE(missing.row, 0);
  EXPECT_FALSE(missing.linked);
  auto target = corner.values[missing.row];
  target[missing.axis] = missing.value;
  EXPECT_EQ(target, detect("Amp Gain 2 Bass 6").values);
}

TEST(CaptureGridTest, NextMeasurementUsesRealDialUnitsAndSkipsUnknownValues) {
  const auto sweep = infer({"Amp Bass 8", "Amp Bass 2", "Amp Bass 7"});
  const auto next = suggest(sweep);
  EXPECT_FALSE(next.linked);
  EXPECT_EQ(next.row, 1);
  EXPECT_EQ(next.axis, 1);
  EXPECT_FLOAT_EQ(next.value, 0.45f);
  EXPECT_FLOAT_EQ(suggest(infer({"Amp Gain 10", "Amp Gain 0"})).value, 0.5f);
  EXPECT_EQ(suggest(infer({"Amp Gain 8", "Amp Gain 8"})).row, -1);
  EXPECT_EQ(suggest(infer({"Amp Gain 5", "Amp Gain 5.001"})).row, -1);
}

TEST(CaptureGridTest, NonUniformSweepUsesAdjacentTakesAndClampsToMeasuredEndpoints) {
  const Grid grid = infer({"SVT Bass 8 Gain 3", "SVT Bass 2 Gain 3", "SVT Bass 3.5 Gain 3"});
  checkAnchors(grid);
  ASSERT_TRUE(grid.rectangular);
  EXPECT_FALSE(grid.active[0]);
  EXPECT_TRUE(grid.active[1]);
  EXPECT_FLOAT_EQ(grid.low[1], 0.2f);
  EXPECT_FLOAT_EQ(grid.high[1], 0.8f);
  EXPECT_FLOAT_EQ(grid.position(2)[1], 0.25f);
  Settings x{};
  x[0] = 0.95f;  // A fixed control cannot affect the mix.
  x[1] = 0.625f;
  const auto w = grid.weights(x);
  EXPECT_FLOAT_EQ(w[0], 0.5f);
  EXPECT_EQ(w[1], 0.0f);
  EXPECT_FLOAT_EQ(w[2], 0.5f);
  x[1] = -1.0f;
  EXPECT_EQ(grid.weights(x)[1], 1.0f);
  x[1] = 2.0f;
  EXPECT_EQ(grid.weights(x)[0], 1.0f);
  x[1] = std::numeric_limits<float>::quiet_NaN();
  checkBlend(grid, x);
}

TEST(CaptureGridTest, FullGridReproducesBilinearMixAndCrossesCellBoundaryContinuously) {
  const Grid grid = infer({"Plexi Gain 0 Mid 3", "Plexi Gain 5 Mid 3", "Plexi Gain 10 Mid 3",
                           "Plexi Gain 0 Mid 7", "Plexi Gain 5 Mid 7", "Plexi Gain 10 Mid 7"});
  ASSERT_TRUE(grid.rectangular);
  checkAnchors(grid);
  Settings x{};
  x[0] = 0.75f;
  x[2] = 0.25f;
  EXPECT_EQ(grid.weights(x), (Weights{0.0f, 0.375f, 0.375f, 0.0f, 0.125f, 0.125f}));
  x[0] = 0.5f - 1e-6f;
  const auto left = grid.weights(x);
  x[0] = 0.5f + 1e-6f;
  const auto right = grid.weights(x);
  for (int i = 0; i < grid.count; ++i)
    EXPECT_NEAR(left[i], right[i], 3e-6f);
}

TEST(CaptureGridTest, LinkedDialsUseEveryMeasuredAxisAndReturnExactlyToEachCapture) {
  const Grid grid = infer({"Atlas Gain 2 Bass 4 Mid 5 Treble 6 Presence 3 Depth 4 Master 7",
                           "Atlas Gain 5 Bass 2 Mid 6 Treble 8 Presence 6 Depth 5 Master 5",
                           "Atlas Gain 8 Bass 6 Mid 7 Treble 4 Presence 9 Depth 6 Master 3"});
  checkAnchors(grid);
  EXPECT_FALSE(grid.rectangular);
  for (int a = 0; a < numAxes; ++a) {
    SCOPED_TRACE(labels[a]);
    EXPECT_TRUE(grid.active[a]);
    auto x = grid.position(0);
    // Bass and Treble already start at the midpoint. Move to the farther endpoint.
    x[a] = x[a] < 0.5f ? 1.0f : 0.0f;
    EXPECT_LT(grid.weights(x)[0], 1.0f);
    auto before = grid.weights(x);
    for (int i = 0; i <= 100; ++i) {
      x[a] = static_cast<float>(i) / 100.0f;
      checkBlend(grid, x);
      const auto now = grid.weights(x);
      if (i > 0)
        for (int j = 0; j < grid.count; ++j)
          EXPECT_NEAR(now[j], before[j], 0.02f);
      before = now;
    }
  }
}

TEST(CaptureGridTest, ExplicitMapSupportsUnlabelledFilesAndRejectsBadState) {
  std::vector<Capture> captures{{"A"}, {"B"}, {"C"}};
  captures[0].values[6] = 0.4f;
  captures[1].values[6] = 0.7f;
  EXPECT_FALSE(build(captures).valid());
  captures[2].values[6] = 0.9f;
  const auto grid = build(captures);
  checkAnchors(grid);
  EXPECT_FLOAT_EQ(grid.position(1)[6], 0.6f);
  for (const auto bad : {-0.1f, 1.1f, std::numeric_limits<float>::infinity(),
                         std::numeric_limits<float>::quiet_NaN()}) {
    captures[2].values[6] = bad;
    EXPECT_FALSE(build(captures).valid());
  }
  for (int a = 0; a < numAxes; ++a) {
    const auto ordered = manual(maxCaptures, a);
    checkAnchors(ordered);
    EXPECT_EQ(std::count(ordered.active.begin(), ordered.active.end(), true), 1);
    EXPECT_FLOAT_EQ(ordered.position(3)[a], 0.6f);
  }
  EXPECT_FALSE(manual(1, 0).valid());
  EXPECT_FALSE(manual(maxCaptures + 1, 0).valid());
  EXPECT_FALSE(manual(2, numAxes).valid());
  EXPECT_FALSE(manual(2, -1).valid());
  EXPECT_EQ(Grid{}.weights(Settings{}), Weights{});
}

}  // namespace
