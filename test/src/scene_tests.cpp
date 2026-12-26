// Scenes through the real processor, with models embedded in the test rig.
#include "chain_test_helpers.h"

#include <limits>

namespace {

juce::ValueTree project(TONE3000Processor& proc) {
  juce::MemoryBlock data;
  proc.getStateInformation(data);
  return juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                       data.getSize() - 4);
}

void set(TONE3000Processor& proc, const char* id, float value) {
  proc.parameters.getParameter(id)->setValueNotifyingHost(value);
}

float get(TONE3000Processor& proc, const char* id) {
  return proc.parameters.getParameter(id)->getValue();
}

int active(TONE3000Processor& proc) {
  return static_cast<int>(proc.getChainState(-1)["activeScene"]);
}

struct TempPresetDir {
  juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-scene-tests-" + juce::Uuid().toString());
  ~TempPresetDir() { dir.deleteRecursively(); }
};

TEST(SceneTest, BoundsOverwriteUndoAndOldProject) {
  ChainTestProcessor proc;
  EXPECT_EQ(static_cast<int>(project(proc)["schemaVersion"]), 1);
  EXPECT_FALSE(proc.storeScene(-1, "Negative"));
  EXPECT_FALSE(proc.storeScene(4, "Outside"));
  EXPECT_FALSE(proc.storeScene(0, "   "));
  EXPECT_FALSE(proc.storeScene(0, "A\tB"));
  EXPECT_FALSE(proc.storeScene(0, juce::String::repeatedString("x", 33)));
  EXPECT_FALSE(proc.recallScene(0));
  EXPECT_FALSE(proc.clearScene(0));
  ASSERT_TRUE(proc.storeScene(3, "  Clean  "));
  const auto cleanRevision = proc.getCurrentChainRevision();
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["atDefault"]));
  EXPECT_EQ(proc.getChainState(-1)["sceneNames"][3].toString(), "Clean");
  ASSERT_TRUE(proc.storeScene(3, "Lead", cleanRevision));
  EXPECT_FALSE(proc.storeScene(3, "Stale", cleanRevision));
  EXPECT_FALSE(proc.clearScene(3, cleanRevision));
  EXPECT_EQ(proc.getChainState(-1)["sceneNames"][3].toString(), "Lead");
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getChainState(-1)["sceneNames"][3].toString(), "Clean");
  ASSERT_TRUE(proc.redoChain());
  EXPECT_EQ(proc.getChainState(-1)["sceneNames"][3].toString(), "Lead");
  ASSERT_TRUE(proc.clearScene(3));
  EXPECT_EQ(active(proc), -1);
  EXPECT_EQ(static_cast<int>(project(proc)["schemaVersion"]), 1);
  ASSERT_TRUE(proc.storeScene(0, "Verse"));
  proc.restoreFromTree(juce::ValueTree("ChainSnapshot"));
  EXPECT_FALSE(proc.recallScene(0));
  EXPECT_EQ(active(proc), -1);
}

TEST(SceneTest, CorruptSlotsAreIsolatedAndCannotChangeTheSound) {
  ChainTestProcessor proc;
  set(proc, "inputLevel", 0.25f);
  ASSERT_TRUE(proc.storeScene(0, "Verse"));
  ASSERT_TRUE(proc.storeScene(1, "Chorus"));
  auto snapshot = project(proc).getChildWithName("ChainSnapshot");
  auto bank = snapshot.getChildWithName("Scenes");
  ASSERT_EQ(bank.getNumChildren(), 2);
  bank.getChild(1).getChildWithName("Params").getChild(0).setProperty(
      "value", std::numeric_limits<double>::quiet_NaN(), nullptr);
  proc.restoreFromTree(snapshot);
  set(proc, "inputLevel", 0.7f);
  EXPECT_EQ(active(proc), -1);
  EXPECT_FALSE(proc.recallScene(1));
  EXPECT_NEAR(get(proc, "inputLevel"), 0.7f, 1e-5f);
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_NEAR(get(proc, "inputLevel"), 0.25f, 1e-5f);
  bank.appendChild(bank.getChild(0).createCopy(), nullptr);
  proc.restoreFromTree(snapshot);
  EXPECT_FALSE(proc.recallScene(0));
}

TEST(SceneTest, VersionedBankAcceptsAdditiveChangesButRejectsAmbiguousValues) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  seedStereoChains(proc, {"cab"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc));
  set(proc, "toneMid", 0.3f);
  ASSERT_TRUE(proc.storeScene(0, "Verse"));
  auto snapshot = project(proc).getChildWithName("ChainSnapshot");
  auto bank = snapshot.getChildWithName("Scenes");
  ASSERT_EQ(static_cast<int>(bank["version"]), 1);
  auto params = bank.getChild(0).getChildWithName("Params");
  params.removeChild(params.getChildWithProperty("id", "pitchEnabled"), nullptr);
  juce::ValueTree extra("Param");
  extra.setProperty("id", "futureControl", nullptr);
  extra.setProperty("value", 0.25, nullptr);
  params.appendChild(extra, nullptr);
  auto eq = bank.getChild(0).getChildWithName("ChainBlocks").getChild(0).getChildWithName("Eq");
  ASSERT_TRUE(eq.isValid());
  eq.setProperty("extra", "ignored", nullptr);
  eq.removeProperty("pre", nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  set(proc, "pitchEnabled", 1);
  set(proc, "toneMid", 0.7f);
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_NEAR(get(proc, "toneMid"), 0.3f, 1e-5f);
  EXPECT_EQ(get(proc, "pitchEnabled"), 0.0f);
  auto resaved = project(proc).getChildWithName("ChainSnapshot").getChildWithName("Scenes");
  EXPECT_FALSE(resaved.toXmlString().contains("futureControl"));
  EXPECT_FALSE(resaved.toXmlString().contains("ignored"));
  params.appendChild(params.getChild(0).createCopy(), nullptr);
  proc.restoreFromTree(snapshot);
  EXPECT_FALSE(proc.recallScene(0));
  params.removeChild(params.getNumChildren() - 1, nullptr);
  bank.setProperty("version", 2, nullptr);
  proc.restoreFromTree(snapshot);
  EXPECT_FALSE(proc.recallScene(0));
  bank.setProperty("version", 1, nullptr);
  eq.getChild(0).setProperty("type", "unknown", nullptr);
  proc.restoreFromTree(snapshot);
  EXPECT_FALSE(proc.recallScene(0));
}

TEST(SceneTest, UndoAndRedoRecallRestoreUnsavedEditsRoutingAndHostParameters) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  seedStereoChains(proc, {"cab", "space"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.storeScene(0, "Parallel"));
  ASSERT_TRUE(proc.setChainBranch("left", "cab"));
  ASSERT_TRUE(proc.storeScene(1, "Shared"));
  ASSERT_TRUE(proc.setBlockParam("space", "mix", 0.23));
  set(proc, "outputLevel", 0.32f);
  const auto before = proc.getChainState(-1);
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto undone = proc.getChainState(-1);
  EXPECT_EQ(active(proc), 1);
  EXPECT_EQ(laneOf(undone, "chainHead"), laneOf(before, "chainHead"));
  EXPECT_NEAR(static_cast<float>(undone["chain"][0]["params"]["mix"]), 0.23f, 1e-5f);
  EXPECT_NEAR(get(proc, "outputLevel"), 0.32f, 1e-5f);
  ASSERT_TRUE(proc.redoChain());
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(active(proc), 0);
  EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
  EXPECT_NEAR(get(proc, "outputLevel"), 0.5f, 1e-5f);
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_NEAR(get(proc, "outputLevel"), 0.32f, 1e-5f);
}

TEST(SceneTest, UndoOnlyRestoresAnInputDisplacedByTheRecalledBranch) {
  using InputMode = TONE3000Processor::InputMode;
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  seedStereoChains(proc, {"cab", "space"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "cab"));
  ASSERT_TRUE(proc.storeScene(0, "Shared"));
  ASSERT_TRUE(proc.clearChainBranch());
  proc.setInputMode(InputMode::Stereo);
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  const auto chain = project(proc).getChildWithName("ChainSnapshot");
  EXPECT_FALSE(chain.hasProperty("inputMode"));
  EXPECT_FALSE(chain.getChildWithName("Scenes").getChild(0).hasProperty("inputMode"));

  for (auto mode : {InputMode::Stereo, InputMode::DualMono}) {
    ASSERT_TRUE(proc.undoChain());
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
    EXPECT_EQ(proc.getInputMode(), mode);
    // The local source can change between undo and redo. The next undo
    // must restore whichever selection this redo had to fold.
    proc.setInputMode(InputMode::DualMono);
    ASSERT_TRUE(proc.redoChain());
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_TRUE(proc.getChainState(-1)["branch"].isObject());
    EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  }

  // An explicit choice of channel survives both directions. A recall
  // that never forced a channel must not start tracking input changes.
  proc.setInputMode(InputMode::Right);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Right);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Right);
  ASSERT_TRUE(proc.recallScene(0));
  proc.setInputMode(InputMode::Left);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
}

TEST(SceneTest, LeavingABranchedSceneBringsBackTheDisplacedInput) {
  using InputMode = TONE3000Processor::InputMode;
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  seedStereoChains(proc, {"cab", "space"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(proc.getInputMode(), InputMode::Stereo);
  ASSERT_TRUE(proc.storeScene(0, "Parallel"));
  ASSERT_TRUE(proc.setChainBranch("left", "cab"));
  ASSERT_TRUE(proc.storeScene(1, "Shared"));

  // The branch folds the feed. The parallel scene gets both inputs back.
  for (int pass = 0; pass < 2; ++pass) {
    ASSERT_TRUE(proc.recallScene(0));
    EXPECT_EQ(proc.getInputMode(), InputMode::Stereo);
    ASSERT_TRUE(proc.recallScene(1));
    EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  }

  // Undo and redo follow the recalls.
  ASSERT_TRUE(proc.recallScene(0));
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Stereo);
  ASSERT_TRUE(waitForChainLoaded(proc));

  // Choosing Left while folded also cancels the return waiting in Redo.
  ASSERT_TRUE(proc.undoChain());
  proc.setInputMode(InputMode::Left);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  proc.setInputMode(InputMode::Stereo);
  ASSERT_TRUE(proc.recallScene(1));
  proc.setInputMode(InputMode::Left);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);

  // An explicit pick wins, and so does a new project.
  ASSERT_TRUE(proc.recallScene(1));
  proc.setInputMode(InputMode::Left);
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  proc.setInputMode(InputMode::Stereo);
  ASSERT_TRUE(proc.recallScene(1));
  const auto snapshot = project(proc).getChildWithName("ChainSnapshot").createCopy();
  proc.restoreFromTree(snapshot, "left");
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
}

TEST(SceneTest, LeavingABranchedSceneBringsBackBothDualMonoVoices) {
  using InputMode = TONE3000Processor::InputMode;
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot, "dual");
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(proc.namEngineVoiceCount("amp"), 2);
  ASSERT_TRUE(proc.storeScene(0, "Dual"));
  proc.setStereoMode(true);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "amp"));
  ASSERT_TRUE(proc.storeScene(1, "Shared"));
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);

  ASSERT_TRUE(proc.recallScene(0));
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(proc.getInputMode(), InputMode::DualMono);
  EXPECT_EQ(proc.namEngineVoiceCount("amp"), 2);
}

TEST(SceneTest, AnEditDuringTheLoadCannotStrandAQueuedMidiScene) {
  juce::ValueTree saved;
  {
    ChainTestProcessor proc;
    juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
    lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
    snapshot.appendChild(lane, nullptr);
    proc.restoreFromTree(snapshot);
    ASSERT_TRUE(waitForChainLoaded(proc));
    ASSERT_TRUE(proc.storeScene(0, "Verse"));
    ASSERT_TRUE(proc.setBlockParam("amp", "mix", 0.4));
    ASSERT_TRUE(proc.storeScene(1, "Chorus"));
    saved = project(proc).getChildWithName("ChainSnapshot").createCopy();
  }
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  proc.restoreFromTree(saved);
  ASSERT_TRUE(proc.isChainEditFadeHeld());
  proc.midiMapper.onSceneRecall(0);  // waits for the amp
  proc.setStereoMode(true);          // takes over the mute the scene waits for
  ASSERT_EQ(active(proc), 1);
  const auto deadline = juce::Time::getMillisecondCounter() + 5000;
  while (active(proc) != 0 && juce::Time::getMillisecondCounter() < deadline)
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
  EXPECT_EQ(active(proc), 0);
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["stereoEnabled"]));
}

TEST(SceneTest, UndoBranchedRecallRestoresBothDualMonoVoices) {
  using InputMode = TONE3000Processor::InputMode;
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "amp"));
  ASSERT_TRUE(proc.storeScene(0, "Shared"));
  ASSERT_TRUE(proc.clearChainBranch());
  proc.setStereoMode(false);
  proc.setInputMode(InputMode::DualMono);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(proc.namEngineVoiceCount("amp"), 2);
  ASSERT_TRUE(proc.recallScene(0));
  for (int pass = 0; pass < 2; ++pass) {
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(proc.getInputMode(), InputMode::Left);
    EXPECT_EQ(proc.namEngineVoiceCount("amp"), 1);
    ASSERT_TRUE(proc.undoChain());
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_TRUE(proc.dualMonoEngaged());
    EXPECT_EQ(proc.namEngineVoiceCount("amp"), 2);
    ASSERT_TRUE(proc.redoChain());
  }
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(proc.getInputMode(), InputMode::Left);
  EXPECT_EQ(proc.namEngineVoiceCount("amp"), 1);
}

TEST(SceneTest, ProjectAndPresetShareEnginesButKeepSeparateSettings) {
  TempPresetDir temporary;
  const auto& dir = temporary.dir;
  ASSERT_TRUE(dir.createDirectory().wasOk());
  {
    ChainTestProcessor proc;
    proc.setPresetStoreForTesting(dir);
    proc.setPlayConfigDetails(2, 2, kFs, 128);
    proc.prepareToPlay(kFs, 128);
    juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
    lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
    lane.appendChild(makeIrBlockTree("cab", 2, 200), nullptr);
    snapshot.appendChild(lane, nullptr);
    proc.restoreFromTree(snapshot);
    ASSERT_TRUE(waitForChainLoaded(proc));
    const auto legacyId = proc.savePreset("Without scenes")["id"].toString();
    ASSERT_TRUE(legacyId.isNotEmpty());

    ASSERT_TRUE(proc.setBlockParam("amp", "enabled", 0));
    ASSERT_TRUE(proc.setBlockParam("amp", "normalize", 0));
    ASSERT_TRUE(proc.setBlockParam("cab", "inputGain", 0.35));
    ASSERT_TRUE(proc.setBlockParam("cab", "outputGain", 0.6));
    ASSERT_TRUE(proc.setBlockParam("cab", "mix", 0.8));
    ASSERT_TRUE(proc.setBlockEqBand("cab", 2, eqBandVar("bell", 840, -6, 1.5)));
    ASSERT_TRUE(proc.setBlockEqPre("cab", true));
    set(proc, "outputLevel", 0.45f);
    set(proc, "gateEnabled", 0);
    ASSERT_TRUE(proc.storeScene(0, "Quiet"));
    ASSERT_TRUE(proc.setBlockParam("amp", "enabled", 1));
    ASSERT_TRUE(proc.setBlockParam("amp", "normalize", 1));
    ASSERT_TRUE(proc.setBlockParam("cab", "mix", 1));
    ASSERT_TRUE(proc.resetBlockEq("cab"));
    set(proc, "outputLevel", 0.65f);
    set(proc, "gateEnabled", 1);
    ASSERT_TRUE(proc.storeScene(1, "Loud"));
    const auto id = proc.savePreset("Two sounds")["id"].toString();
    ASSERT_TRUE(id.isNotEmpty());
    ASSERT_TRUE(proc.loadPreset(legacyId));
    EXPECT_FALSE(proc.recallScene(1));
    ASSERT_TRUE(proc.loadPreset(id));
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(active(proc), 1);
    auto state = project(proc);
    EXPECT_EQ(static_cast<int>(state["schemaVersion"]), 2);
    const auto bank = state.getChildWithName("ChainSnapshot").getChildWithName("Scenes");
    ASSERT_EQ(bank.getNumChildren(), 2);
    EXPECT_FALSE(bank.toXmlString().contains("ModelCache"));
    EXPECT_FALSE(bank.toXmlString().contains("toneJson"));
    juce::MemoryBlock data;
    proc.getStateInformation(data);
    ChainTestProcessor restored;
    restored.setPlayConfigDetails(2, 2, kFs, 128);
    restored.prepareToPlay(kFs, 128);
    restored.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
    ASSERT_TRUE(waitForChainLoaded(restored));
    EXPECT_TRUE(bank.isEquivalentTo(project(restored).getChildWithName("ChainSnapshot")
                                       .getChildWithName("Scenes")));
    set(restored, "calibrateInput", 1);
    set(restored, "chainSoloLeft", 1);
    ASSERT_TRUE(restored.recallScene(0));
    EXPECT_FALSE(restored.isChainEditFadeHeld());
    EXPECT_EQ(active(restored), 0);
    const auto rig = restored.getChainState(-1);
    EXPECT_TRUE(static_cast<bool>(rig["chain"][0]["loaded"]));
    EXPECT_FALSE(static_cast<bool>(rig["chain"][0]["modelLoading"]));
    const auto amp = rig["chain"][0]["params"], cab = rig["chain"][1]["params"];
    EXPECT_FALSE(static_cast<bool>(amp["enabled"]));
    EXPECT_FALSE(static_cast<bool>(amp["normalize"]));
    EXPECT_NEAR(static_cast<float>(cab["inputGain"]), 0.35f, 1e-5f);
    EXPECT_NEAR(static_cast<float>(cab["outputGain"]), 0.6f, 1e-5f);
    EXPECT_NEAR(static_cast<float>(cab["mix"]), 0.8f, 1e-5f);
    EXPECT_TRUE(static_cast<bool>(cab["eq"]["pre"]));
    EXPECT_EQ(static_cast<float>(cab["eq"]["bands"][2]["gainDb"]), -6.0f);
    EXPECT_NEAR(get(restored, "outputLevel"), 0.45f, 1e-5f);
    EXPECT_EQ(get(restored, "gateEnabled"), 0.0f);
    EXPECT_EQ(get(restored, "calibrateInput"), 1.0f);
    EXPECT_EQ(get(restored, "chainSoloLeft"), 1.0f);
    ASSERT_TRUE(restored.recallScene(1));
    EXPECT_TRUE(static_cast<bool>(restored.getChainState(-1)["chain"][0]["params"]["enabled"]));
    EXPECT_NEAR(get(restored, "outputLevel"), 0.65f, 1e-5f);
  }
}

TEST(SceneTest, SpreadPlacementReusesThePreparedVoiceEvenAfterProjectRestore) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(proc.namEngineVoiceCount("amp"), 1);
  ASSERT_TRUE(proc.storeScene(0, "Post"));
  proc.setSpreadPre(true);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(proc.namEngineVoiceCount("amp"), 2);
  ASSERT_TRUE(proc.storeScene(1, "Pre"));
  ASSERT_TRUE(proc.recallScene(1));
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  ASSERT_TRUE(proc.recallScene(0));
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  EXPECT_EQ(proc.namEngineVoiceCount("amp"), 1);
  const auto saved = project(proc).getChildWithName("ChainSnapshot");
  ASSERT_TRUE(proc.recallScene(1));
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  EXPECT_EQ(proc.namEngineVoiceCount("amp"), 2);

  // Cold start on Post. Pre must already be prepared on the first stomp.
  ChainTestProcessor restored;
  restored.setPlayConfigDetails(2, 2, kFs, 128);
  restored.prepareToPlay(kFs, 128);
  restored.restoreFromTree(saved);
  ASSERT_TRUE(waitForChainLoaded(restored));
  ASSERT_EQ(restored.namEngineVoiceCount("amp"), 1);
  ASSERT_TRUE(restored.recallScene(1));
  EXPECT_EQ(restored.namEngineVoiceCount("amp"), 2);
  EXPECT_FALSE(restored.isChainEditFadeHeld());
  ASSERT_TRUE(restored.recallScene(0));
  EXPECT_EQ(restored.namEngineVoiceCount("amp"), 1);

  // A parked voice must never replace a fresh, independent right input.
  restored.setInputMode(TONE3000Processor::InputMode::DualMono);
  ASSERT_TRUE(waitForChainLoaded(restored));
  restored.prepareToPlay(kFs, 128);
  ASSERT_TRUE(restored.dualMonoEngaged());
  const auto left = makeNoise(8192, 71, 0.1f), right = makeNoise(8192, 73, 0.1f);
  ChainTestProcessor reference;
  reference.setPlayConfigDetails(2, 2, kFs, 128);
  reference.prepareToPlay(kFs, 128);
  reference.restoreFromTree(snapshot, "dual");
  ASSERT_TRUE(waitForChainLoaded(reference));
  reference.prepareToPlay(kFs, 128);
  ASSERT_TRUE(reference.dualMonoEngaged());
  processStereoLR(restored, left, right, 128);
  processStereoLR(reference, left, right, 128);
  for (const int index : {1, 0, 1}) {
    ASSERT_TRUE(restored.recallScene(index));
    ASSERT_EQ(restored.namEngineVoiceCount("amp"), 2);
    const auto actual = processStereoLR(restored, left, right, 128);
    const auto expected = processStereoLR(reference, left, right, 128);
    EXPECT_GT(settledMaxChannelDiff(actual.first, actual.second, 0), 1e-3f);
    EXPECT_EQ(settledMaxChannelDiff(actual.first, expected.first, 0), 0.0f);
    EXPECT_EQ(settledMaxChannelDiff(actual.second, expected.second, 0), 0.0f);
  }
}

TEST(SceneTest, BranchMergeAndBlockIdentitySurviveReordering) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  seedStereoChains(proc, {"a", "b", "c"}, {"d"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto original = proc.getChainState(-1);
  ASSERT_TRUE(proc.storeScene(0, "Parallel"));
  ASSERT_TRUE(proc.setChainBranch("left", "a"));
  ASSERT_TRUE(proc.setChainMerge("left", "b"));
  const auto branched = proc.getChainState(-1);
  set(proc, "toneMid", 0.2f);
  ASSERT_TRUE(proc.storeScene(1, "Shared"));
  for (int pass = 0; pass < 3; ++pass) {
    ASSERT_TRUE(proc.recallScene(0));
    EXPECT_EQ(laneOf(proc.getChainState(-1), "chain"), laneOf(original, "chain"));
    EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
    ASSERT_TRUE(proc.recallScene(1));
    const auto recalled = proc.getChainState(-1);
    for (const auto* key : {"chain", "chainRight", "chainHead", "chainTail"})
      EXPECT_EQ(laneOf(recalled, key), laneOf(branched, key));
    EXPECT_FALSE(proc.isChainEditFadeHeld());
  }
  ASSERT_TRUE(proc.removeChainBlock("d"));
  EXPECT_FALSE(proc.recallScene(0));
  EXPECT_NEAR(get(proc, "toneMid"), 0.2f, 1e-5f);
  EXPECT_TRUE(proc.getChainState(-1)["branch"].isObject());
}

TEST(SceneTest, LevelTransitionsAreContinuousAtSmallAndLargeHostBlocks) {
  for (const auto sampleRate : {44100.0, 48000.0, 96000.0}) {
    for (int channels : {1, 2}) {
      const int frames = channels == 1 ? 32 : 512;
      SCOPED_TRACE(sampleRate);
      SCOPED_TRACE(channels);
      ChainTestProcessor proc;
      proc.setPlayConfigDetails(channels, channels, sampleRate, frames);
      proc.prepareToPlay(sampleRate, frames);
      set(proc, "gateEnabled", 0);
      set(proc, "inputLevel", 0.3f);
      ASSERT_TRUE(proc.storeScene(0, "Quiet"));
      set(proc, "inputLevel", 0.6f);
      ASSERT_TRUE(proc.storeScene(1, "Loud"));
      juce::AudioBuffer<float> buffer(channels, frames);
      juce::MidiBuffer midi;
      const auto run = [&] {
        for (int ch = 0; ch < channels; ++ch)
          std::fill_n(buffer.getWritePointer(ch), frames, 0.1f);
        proc.processBlock(buffer, midi);
      };
      for (int i = 0; i < 10; ++i) run();
      const auto last = buffer.getSample(0, frames - 1);
      ASSERT_TRUE(proc.recallScene(0));
      run();
      EXPECT_NEAR(buffer.getSample(0, 0), last, 1e-5f);
      EXPECT_FALSE(proc.isChainEditFadeHeld());
      EXPECT_GT(buffer.getMagnitude(0, frames), 1e-4f);
      auto previous = last;
      float largestStep = 0;
      for (int block = 0; block < 4; ++block) {
        if (block != 0) run();
        for (int frame = 0; frame < frames; ++frame) {
          const auto sample = buffer.getSample(0, frame);
          largestStep = std::max(largestStep, std::abs(sample - previous));
          previous = sample;
        }
      }
      // The input gain switch alone would cause a step of about 0.14.
      // Check the whole transition, including every host block boundary.
      EXPECT_LT(largestStep, 0.02f);
      for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(proc.recallScene(i % 2));
        run();
        EXPECT_TRUE(std::isfinite(buffer.getMagnitude(0, frames)));
      }
    }
  }
}

TEST(SceneTest, PitchRecallNotifiesHostOfWindowLatencyAndPower) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  ASSERT_TRUE(proc.storeScene(0, "Dry"));
  set(proc, "pitchEnabled", 1);
  set(proc, "pitchWindow", 1);
  set(proc, "pitchSemitones", 0.25f);
  ASSERT_TRUE(proc.storeScene(1, "Shifted"));
  const auto latencyIs = [&](int expected) {
    const auto deadline = juce::Time::getMillisecondCounter() + 2000;
    do {
      juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
      if (proc.getLatencySamples() == expected)
        return true;
    } while (juce::Time::getMillisecondCounter() < deadline);
    return false;
  };
  const int shifted = PitchShift::latencySamples(PitchShift::Window::ms60, kFs);
  ASSERT_TRUE(latencyIs(shifted));
  ASSERT_TRUE(proc.recallScene(0));
  ASSERT_TRUE(latencyIs(0));
  ASSERT_TRUE(proc.recallScene(1));
  EXPECT_TRUE(latencyIs(shifted));
  EXPECT_NEAR(get(proc, "pitchSemitones"), 0.25f, 1e-4f);
}

TEST(SceneTest, DormantRightAmpDoesNotReplayItsLastInputOnReactivation) {
  juce::ValueTree snapshot("ChainSnapshot"), right("RightChainBlocks");
  right.appendChild(makeNamBlockTree("right", 1, 100), nullptr);
  snapshot.appendChild(right, nullptr);
  ChainTestProcessor hot, cold;
  for (auto* p : {&hot, &cold}) {
    p->setPlayConfigDetails(2, 2, kFs, 128);
    p->prepareToPlay(kFs, 128);
    p->restoreFromTree(snapshot);
    ASSERT_TRUE(waitForChainLoaded(*p));
    set(*p, "gateEnabled", 0);
    ASSERT_TRUE(p->storeScene(0, "Left only"));
    p->setStereoMode(true);
    ASSERT_TRUE(p->storeScene(1, "Pair"));
  }
  processStereo(hot, makeNoise(8192, 431, 0.5f), 128);
  processStereo(cold, std::vector<float>(8192), 128);
  for (auto* p : {&hot, &cold}) {
    ASSERT_TRUE(p->recallScene(0));
    // Let both DC blockers settle, with the right engines dormant.
    processStereo(*p, std::vector<float>(48000), 128);
  }
  letAudioGoIdle();
  ASSERT_TRUE(hot.recallScene(1));
  ASSERT_TRUE(cold.recallScene(1));
  const auto a = processStereo(hot, std::vector<float>(2048), 128).second;
  const auto b = processStereo(cold, std::vector<float>(2048), 128).second;
  float error = 0;
  for (size_t i = 0; i < a.size(); ++i)
    error = std::max(error, std::abs(a[i] - b[i]));
  EXPECT_LT(error, 1e-5f);
}

TEST(SceneTest, ReorderingAnInsertAndChangingAFlatEqLeavesAudioIntact) {
  ChainTestProcessor proc, reference;
  for (auto* p : {&proc, &reference}) {
    p->setPlayConfigDetails(2, 2, kFs, 128);
    p->prepareToPlay(kFs, 128);
    seedStereoChains(*p, {"cab"}, {});
    ASSERT_TRUE(waitForChainLoaded(*p));
    set(*p, "gateEnabled", 0);
  }
  ASSERT_TRUE(proc.storeScene(0, "Original"));
  ASSERT_TRUE(proc.setBlockEqPre("cab", true));
  const auto rig = proc.getChainState(-1);
  std::vector<std::string> ids;
  for (const auto& b : *rig["chain"].getArray())
    ids.push_back(b["blockId"].toString().toStdString());
  ASSERT_GE(ids.size(), 2u);
  std::swap(ids[0], ids[1]);
  ASSERT_TRUE(proc.reorderChainBlocks(ids));
  const auto noise = makeNoise(8192, 36, 0.2f);
  processStereo(proc, noise, 128);
  processStereo(reference, noise, 128);
  ASSERT_TRUE(proc.recallScene(0));
  const auto output = processStereo(proc, noise, 128);
  const auto unchanged = processStereo(reference, noise, 128);
  EXPECT_EQ(output, unchanged);
}

TEST(SceneTest, BypassingReverbLeavesTheOutgoingTailAudible) {
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("space", 1, 100, "reverb-ir-mono-test.wav", "space"), nullptr);
  snapshot.appendChild(lane, nullptr);
  ChainTestProcessor proc, reference;
  for (auto* p : {&proc, &reference}) {
    p->setPlayConfigDetails(2, 2, kFs, 128);
    p->setNonRealtime(true);
    p->prepareToPlay(kFs, 128);
    p->restoreFromTree(snapshot);
    ASSERT_TRUE(waitForChainLoaded(*p));
    set(*p, "gateEnabled", 0);
    ASSERT_TRUE(p->setBlockParam("space", "mix", 0.65));
    ASSERT_TRUE(p->setBlockParam("space", "outputGain", 0.25));
  }
  ASSERT_TRUE(proc.setBlockParam("space", "enabled", 0));
  ASSERT_TRUE(proc.storeScene(0, "Dry"));
  ASSERT_TRUE(proc.setBlockParam("space", "enabled", 1));
  ASSERT_TRUE(proc.storeScene(1, "Room"));
  const auto noise = makeNoise(16384, 748, 0.25f);
  processStereo(proc, noise, 128);
  processStereo(reference, noise, 128);
  ASSERT_TRUE(proc.recallScene(0));
  const std::vector<float> silence(16384);
  const auto tail = processStereo(proc, silence, 128).first;
  const auto uninterrupted = processStereo(reference, silence, 128).first;
  // The return should match an uninterrupted reverb fed silence, including
  // the bypass glide. Non-unity output gain exposes a double-applied ramp.
  double power = 0, error = 0;
  for (size_t i = 0; i < tail.size(); ++i) {
    const double delta = tail[i] - uninterrupted[i];
    error += delta * delta;
    power += uninterrupted[i] * uninterrupted[i];
  }
  ASSERT_GT(power, 1e-8);
  EXPECT_LT(error, 1e-6 * power);
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  ASSERT_TRUE(proc.recallScene(1));
}

}  // namespace
