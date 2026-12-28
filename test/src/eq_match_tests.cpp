#include "chain_test_helpers.h"

#include <limits>

namespace {
constexpr int kBlock = 512;
constexpr auto kId = "match-cab";

juce::String eqState(ChainTestProcessor& processor) {
  const auto chain = processor.getChainState(-1);
  return juce::JSON::toString(chain["chain"][0]["params"]["eq"]);
}

EqMatchCapture::Ptr newTake(ChainTestProcessor& processor) {
  const auto state = processor.getChainState(-1);
  return std::make_shared<EqMatchCapture>(static_cast<double>(state["sampleRate"]),
                                          processor.getEqMatchRevision());
}

double probe(ChainTestProcessor& processor) {
  constexpr double hz = 1600;
  const auto output = processStereo(processor, makeSine(48 * kBlock, hz, 0.10f)).first;
  return db(goertzelPower(output.data() + 16 * kBlock, 32 * kBlock, hz));
}
}  // namespace

TEST(EqMatchTest, CaptureStopsAtTheRequestedFrameAndKeepsBothSides) {
  EqMatchCapture capture(kFs, 1);
  juce::AudioBuffer<float> data(2, 511);
  for (int i = 0; i < data.getNumSamples(); ++i) {
    data.setSample(0, i, 0.1f);
    data.setSample(1, i, -0.1f);
  }
  capture.push(data);
  EXPECT_EQ(capture.completed(), nullptr);
  for (int i = 0; i < capture.frames / data.getNumSamples(); ++i) capture.push(data);
  ASSERT_NE(capture.completed(), nullptr);
  data.clear();
  capture.push(data);
  EXPECT_EQ(capture.size(), capture.frames);
  EXPECT_FLOAT_EQ(capture.completed()->getSample(0, capture.frames - 1), 0.1f);
  EXPECT_FLOAT_EQ(capture.completed()->getSample(1, capture.frames - 1), -0.1f);
}

TEST(EqMatchTest, ListenAndCompareAreTransientThenApplyAndUndoAllGainsTogether) {
  ChainTestProcessor processor;
  processor.setPlayConfigDetails(2, 2, kFs, kBlock);
  processor.prepareToPlay(kFs, kBlock);
  seedStereoChains(processor, {kId}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  const auto before = eqState(processor);
  auto take = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, take));
  const EqMatchCapture::Changes changes{0, 1, 0, -6, -1, 0};
  EXPECT_FALSE(processor.previewEqMatch(kId, take, changes, true));  // unfinished
  processStereo(processor, makeSine(300 * kBlock, 1600, 0.10f));
  ASSERT_NE(take->completed(), nullptr);
  EXPECT_GT(take->completed()->getMagnitude(0, take->frames), 1.0e-5f);
  const double a = probe(processor);
  ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, false));
  EXPECT_NEAR(probe(processor), a, 0.25);  // the initial proposal keeps A audible
  ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, true));
  const double b = probe(processor);
  EXPECT_LT(b, a - 4.0);
  EXPECT_EQ(eqState(processor), before);
  EXPECT_EQ(processor.getEqMatchRevision(), take->revision);
  ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, false));
  EXPECT_NEAR(probe(processor), a, 0.25);
  ASSERT_TRUE(processor.finishEqMatch(kId, take, true));  // Apply while A is selected
  EXPECT_NEAR(probe(processor), b, 0.25);
  const auto applied = eqState(processor);
  EXPECT_NE(applied, before);
  EXPECT_FALSE(processor.finishEqMatch(kId, take, true));
  letAudioGoIdle();
  ASSERT_TRUE(processor.undoChain());
  EXPECT_EQ(eqState(processor), before);
  ASSERT_TRUE(processor.redoChain());
  EXPECT_EQ(eqState(processor), applied);
}

TEST(EqMatchTest, CancelRejectsOldOwnersAndInvalidGainsWithoutAnEdit) {
  ChainTestProcessor processor;
  processor.setPlayConfigDetails(2, 2, kFs, kBlock);
  processor.prepareToPlay(kFs, kBlock);
  seedStereoChains(processor, {kId}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  ASSERT_TRUE(processor.setBlockEqPre(kId, true));
  const auto before = eqState(processor);
  const auto stale = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, stale));
  const auto take = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, take));
  EXPECT_FALSE(processor.finishEqMatch(kId, stale, false));
  processStereo(processor, makeSine(300 * kBlock, 1600, 0.10f));
  ASSERT_NE(take->completed(), nullptr);
  EXPECT_EQ(stale->size(), 0);
  EqMatchCapture::Changes changes{};
  changes[2] = std::numeric_limits<double>::quiet_NaN();
  EXPECT_FALSE(processor.previewEqMatch(kId, take, changes, true));
  changes[2] = EqMatchCapture::maxChangeDb + 1;
  EXPECT_FALSE(processor.previewEqMatch(kId, take, changes, true));
  EXPECT_FALSE(processor.finishEqMatch(kId, take, true));
  const auto a = probe(processor);
  changes[2] = 0;
  changes[3] = 5;
  ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, true));
  EXPECT_GT(probe(processor), a + 4);
  ASSERT_TRUE(processor.finishEqMatch(kId, take, false));
  EXPECT_NEAR(probe(processor), a, 0.25);
  EXPECT_EQ(eqState(processor), before);
  EXPECT_EQ(processor.getEqMatchRevision(), take->revision);
  auto replaced = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, replaced));
  ASSERT_TRUE(processor.setBlockEqEnabled(kId, false));
  EXPECT_FALSE(processor.finishEqMatch(kId, replaced, true));
  EXPECT_FALSE(processor.beginEqMatch(kId, newTake(processor)));
}

TEST(EqMatchTest, OnlyControlsAfterTheChainLeaveAComparisonOpen) {
  struct TempPresets {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("t3k-match-" + juce::Uuid().toString());
    ~TempPresets() { dir.deleteRecursively(); }
  } temp;
  ASSERT_TRUE(temp.dir.createDirectory().wasOk());
  ChainTestProcessor processor;
  processor.setPresetStoreForTesting(temp.dir);
  processor.setPlayConfigDetails(2, 2, kFs, kBlock);
  processor.prepareToPlay(kFs, kBlock);
  seedStereoChains(processor, {kId}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  const auto take = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, take));
  processStereo(processor, makeSine(300 * kBlock, 1600, 0.10f));
  ASSERT_NE(take->completed(), nullptr);
  const EqMatchCapture::Changes changes{0, 0, 0, -6, 0, 0};
  ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, true));
  const auto settle = [&](const char* id, float value) {
    const auto before = processor.getCurrentChainRevision();
    processor.parameters.getParameter(id)->setValueNotifyingHost(value);
    juce::Thread::sleep(450);
    EXPECT_GT(processor.getCurrentChainRevision(), before) << id << " still reaches the editor";
  };

  settle("outputLevel", 0.3f);
  settle("toneBass", 0.7f);
  processor.parameters.getParameter("chainSoloLeft")->setValueNotifyingHost(1);  // no merge
  EXPECT_EQ(processor.getEqMatchRevision(), take->revision);

  const auto beforeSave = processor.getCurrentChainRevision();
  const auto preset = processor.savePreset("Comparison");
  ASSERT_TRUE(preset.isObject());
  EXPECT_GT(processor.getCurrentChainRevision(), beforeSave);
  EXPECT_EQ(processor.getEqMatchRevision(), take->revision);
  EXPECT_TRUE(processor.previewEqMatch(kId, take, changes, true));
  ASSERT_TRUE(processor.renamePreset(preset["id"].toString(), "Renamed"));
  ASSERT_TRUE(processor.deletePreset(preset["id"].toString()));
  const auto beforeRefresh = processor.getCurrentChainRevision();
  ASSERT_TRUE(processor.refreshToneMetadata(R"({"id":1,"title":"Updated","format":"ir"})"));
  EXPECT_GT(processor.getCurrentChainRevision(), beforeRefresh);
  EXPECT_EQ(processor.getEqMatchRevision(), take->revision);
  EXPECT_TRUE(processor.previewEqMatch(kId, take, changes, true));

  // Automation must close Apply immediately, even while the UI defers its resync.
  const auto before = processor.getCurrentChainRevision();
  const auto original = eqState(processor);
  for (const float level : {0.3f, 0.4f, 0.5f}) {
    const auto revision = processor.getEqMatchRevision();
    processor.parameters.getParameter("inputLevel")->setValueNotifyingHost(level);
    EXPECT_NE(processor.getEqMatchRevision(), revision);
    EXPECT_EQ(processor.getCurrentChainRevision(), before);
    EXPECT_FALSE(processor.finishEqMatch(kId, take, true));
    EXPECT_FALSE(processor.previewEqMatch(kId, take, changes, true));
  }
  EXPECT_EQ(eqState(processor), original);

  // A new take started after the last edit survives the editor's later refresh.
  const auto fresh = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, fresh));
  juce::Thread::sleep(450);
  EXPECT_GT(processor.getCurrentChainRevision(), before);
  EXPECT_EQ(processor.getEqMatchRevision(), fresh->revision);
  ASSERT_TRUE(processor.setBlockParam(kId, "inputGain", 0.4));
  EXPECT_NE(processor.getEqMatchRevision(), fresh->revision);
}

TEST(EqMatchTest, SoloChangesInvalidateOnlyTheMergedTail) {
  ChainTestProcessor processor;
  processor.setPlayConfigDetails(2, 2, kFs, kBlock);
  processor.prepareToPlay(kFs, kBlock);
  seedStereoChains(processor, {"left", kId}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(processor));
  ASSERT_TRUE(processor.setChainMerge("left", "left"));
  const EqMatchCapture::Changes changes{0, 0, 0, -6, 0, 0};
  for (const auto* id : {"chainSoloLeft", "chainSoloRight"}) {
    SCOPED_TRACE(id);
    auto* solo = processor.parameters.getParameter(id);
    const auto upstream = newTake(processor);
    ASSERT_TRUE(processor.beginEqMatch("left", upstream));
    processStereo(processor, makeSine(300 * kBlock, 1600, 0.10f));
    ASSERT_TRUE(processor.previewEqMatch("left", upstream, changes, true));
    solo->setValueNotifyingHost(1);
    EXPECT_EQ(processor.getEqMatchRevision(), upstream->revision);
    EXPECT_TRUE(processor.previewEqMatch("left", upstream, changes, true));
    ASSERT_TRUE(processor.finishEqMatch("left", upstream, false));

    const auto take = newTake(processor);
    ASSERT_TRUE(processor.beginEqMatch(kId, take));
    processStereo(processor, makeSine(300 * kBlock, 1600, 0.10f));
    ASSERT_TRUE(processor.previewEqMatch(kId, take, changes, true));
    solo->setValueNotifyingHost(0);
    EXPECT_NE(processor.getEqMatchRevision(), take->revision);
    EXPECT_FALSE(processor.finishEqMatch(kId, take, true));
    EXPECT_TRUE(processor.finishEqMatch(kId, take, false));
  }
}

TEST(EqMatchTest, ARestartedEngineEndsTheTakeOpenly) {
  ChainTestProcessor processor;
  processor.setPlayConfigDetails(2, 2, kFs, kBlock);
  processor.prepareToPlay(kFs, kBlock);
  seedStereoChains(processor, {kId}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  const auto take = newTake(processor);
  ASSERT_TRUE(processor.beginEqMatch(kId, take));
  processor.prepareToPlay(kFs, kBlock / 2);
  EXPECT_NE(processor.getEqMatchRevision(), take->revision) << "the panel must learn that the take ended";
  EXPECT_FALSE(processor.finishEqMatch(kId, take, false));
}
