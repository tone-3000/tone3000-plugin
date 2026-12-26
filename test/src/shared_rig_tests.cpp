#include "SharedRig.h"
#include "chain_test_helpers.h"

namespace {

using namespace t3k::rigs;

std::vector<float> settings(TONE3000Processor& processor) {
  std::vector<float> values;
  for (const auto& id : parameterIds())
    values.push_back(processor.parameters.getParameter(id)->getValue());
  return values;
}

TEST(SharedRigTest, StereoRecipePreservesAudioWithoutTransferringModelData) {
  ChainTestProcessor source, restored;
  for (auto* p : {&source, &restored}) {
    p->setPlayConfigDetails(2, 2, 48000, 512);
    p->prepareToPlay(48000, 512);
  }
  seedStereoChains(source, {"left-cab"}, {"right-cab"});
  ASSERT_TRUE(waitForChainLoaded(source));
  ASSERT_TRUE(source.setBlockEqBand("left-cab", 2, eqBandVar("bell", 750, 6, 1.2)));
  ASSERT_TRUE(source.setBlockEqPre("left-cab", true));
  ASSERT_TRUE(source.setBlockParam("right-cab", "mix", 0.35));
  auto snapshot = source.sharedRigSnapshot();
  auto left = snapshot.getChildWithName("ChainBlocks").getChild(0);
  ASSERT_FALSE(left.getChildWithName("ModelCache").isValid());
  // Even an extra cache, artwork or arbitrary private payload in a source
  // tree may not enter the file. The wire shape is an allowlist.
  left.appendChild(makeIrBlockTree("private", 1, 100).getChildWithName("ModelCache").createCopy(), nullptr);
  left.setProperty("local_image", "file:///private.jpg", nullptr);

  Recipe exported, imported;
  ASSERT_TRUE(encode({"Wide cab", "sample_creator", "Rock"}, snapshot, settings(source), exported).wasOk());
  for (auto key : {"private", "left-cab", "test.invalid", "ModelCache", "file:", "toneJson", "Test IR"})
    EXPECT_FALSE(exported.text.contains(key));
  ASSERT_TRUE(parse(exported.text, imported).wasOk());
  ASSERT_EQ(imported.blocks.size(), 2u);
  EXPECT_TRUE(imported.stereo());
  EXPECT_NE(imported.blocks[0]["id"].toString(), exported.blocks[0]["id"].toString());
  EXPECT_TRUE(bool(imported.blocks[0].getChildWithName("Eq")["pre"]));
  EXPECT_NEAR(double(imported.blocks[1]["mix"]), 0.35, 1e-6);

  // Substitute the exact test IRs locally in place of a catalog download.
  // Both processors run the real DSP at identical settings.
  for (auto& block : imported.blocks) {
    EXPECT_FALSE(block.hasProperty("toneJson"));
    EXPECT_FALSE(block.getChildWithName("ModelCache").isValid());
    const auto ir = makeIrBlockTree("fixture", block["toneId"], block["activeModelId"]);
    block.setProperty("toneJson", ir["toneJson"], nullptr);
    block.appendChild(ir.getChildWithName("ModelCache").createCopy(), nullptr);
  }
  restored.restoreFromTree(imported.preset.getChildWithName("ChainSnapshot"));
  ASSERT_TRUE(waitForChainLoaded(restored));
  const auto noise = makeNoise(240 * 512, 4703, 0.2f);
  const auto a = processStereo(source, noise);
  const auto b = processStereo(restored, noise);
  EXPECT_GT(settledMaxChannelDiff(a.first, a.second), 0.001f);
  EXPECT_LT(settledMaxChannelDiff(a.first, b.first), 1.0e-4f);
  EXPECT_LT(settledMaxChannelDiff(a.second, b.second), 1.0e-4f);
}

TEST(SharedRigTest, PendingSwapSharesTheSelectedToneFormatWithItsIds) {
  ChainTestProcessor processor;
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  auto amp = makeNamBlockTree("amp", 11, 101);
  auto cab = makeIrBlockTree("cab", 22, 202);
  amp.setProperty("type", "ir", nullptr);
  cab.setProperty("type", "nam", nullptr);
  for (auto block : {amp, cab}) {
    block.appendChild(BlockEq().toValueTree(), nullptr);
    lane.appendChild(block, nullptr);
  }
  snapshot.appendChild(lane, nullptr);
  Recipe rig;
  ASSERT_TRUE(encode({"Swap", {}, {}}, snapshot, settings(processor), rig).wasOk());
  ASSERT_EQ(rig.blocks.size(), 2u);
  EXPECT_EQ(rig.blocks[0]["type"].toString(), "nam");
  EXPECT_EQ(int(rig.blocks[0]["toneId"]), 11);
  EXPECT_EQ(int(rig.blocks[0]["activeModelId"]), 101);
  EXPECT_EQ(rig.blocks[1]["type"].toString(), "ir");
  EXPECT_EQ(int(rig.blocks[1]["toneId"]), 22);
  EXPECT_EQ(int(rig.blocks[1]["activeModelId"]), 202);
}

TEST(SharedRigTest, OfflineControlsArePreparedWithoutChangingTheLiveRig) {
  ChainTestProcessor processor;
  auto* bass = processor.parameters.getParameter("toneBass");
  bass->setValueNotifyingHost(0.75f);
  Recipe rig;
  ASSERT_TRUE(encode({"Bass boost", {}, {}}, processor.sharedRigSnapshot(), settings(processor), rig).wasOk());
  bass->setValueNotifyingHost(0.25f);
  auto request = std::make_shared<Request>();
  TONE3000Processor::RigAction apply;
  processor.prepareSharedRig(rig.text, {}, request, [&](const juce::String& error, auto action) {
    EXPECT_TRUE(error.isEmpty());
    apply = std::move(action);
  });
  for (int i = 0; i < 200 && !apply; ++i)
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
  ASSERT_TRUE(bool(apply));
  EXPECT_NEAR(bass->getValue(), 0.25f, 0.001f);
  EXPECT_TRUE(apply(processor));
  EXPECT_NEAR(bass->getValue(), 0.75f, 0.001f);
}

// Exercise the real asynchronous staging and splice with a fixture instead
// of an authenticated network connection. A stall imitates a blocked read.
struct RigProcessor : ChainTestProcessor {
  bool stall = false;
  juce::WaitableEvent started, interrupted, finished;
  std::atomic<int> downloads{0};

  std::vector<uint8_t> fetchModelFromUrl(const juce::String&, size_t,
                                         const std::weak_ptr<Request>* request) override {
    ++downloads;
    if (stall && request) {
      {
        auto owner = request->lock();
        if (!owner) return {};
        owner->interrupt = [this] { interrupted.signal(); };
      }
      started.signal();
      if (interrupted.wait(5000)) finished.signal();
      return {};
    }
    juce::MemoryBlock bytes;
    if (!testFile("a2-amp-test.nam").loadFileAsData(bytes)) return {};
    const auto* begin = static_cast<const uint8_t*>(bytes.getData());
    return {begin, begin + bytes.getSize()};
  }
};

const juce::String catalogAmp =
    R"({"id":1,"format":"nam","models":[{"id":100,"model_url":"https://www.tone3000.com/api/v1/models/100/download/amp.nam"}]})";

Recipe ampRecipe(RigProcessor& processor, bool stereo, bool pre) {
  juce::ValueTree snapshot("ChainSnapshot"), left("ChainBlocks");
  snapshot.setProperty("stereoEnabled", stereo, nullptr);
  snapshot.setProperty("spreadPre", pre, nullptr);
  auto amp = makeNamBlockTree("source", 1, 100);
  amp.appendChild(BlockEq().toValueTree(), nullptr);
  left.appendChild(amp, nullptr);
  snapshot.appendChild(left, nullptr);
  Recipe recipe;
  EXPECT_TRUE(encode({"Shared amp", {}, {}}, snapshot, settings(processor), recipe).wasOk());
  return recipe;
}

TONE3000Processor::RigAction prepareAmp(RigProcessor& processor, bool stereo, bool pre) {
  auto request = std::make_shared<Request>();
  TONE3000Processor::RigAction apply;
  bool done = false;
  processor.prepareSharedRig(ampRecipe(processor, stereo, pre).text, {catalogAmp}, request,
      [&](const juce::String& error, auto action) {
        EXPECT_TRUE(error.isEmpty()) << error.toStdString();
        apply = std::move(action);
        done = true;
      });
  for (int i = 0; i < 2000 && !done; ++i)
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
  return apply;
}

TEST(SharedRigTest, SpreadPreAndStereoUseDestinationVoicesWithoutReloadingUnderMute) {
  RigProcessor processor;
  processor.setPlayConfigDetails(2, 2, 48000, 512);
  processor.prepareToPlay(48000, 512);
  ASSERT_FALSE(processor.isSpreadPre());
  for (const bool stereo : {false, true, false}) {
    auto apply = prepareAmp(processor, stereo, true);
    ASSERT_TRUE(bool(apply));
    ASSERT_TRUE(apply(processor));
    const auto lane = laneOf(processor.getChainState(-1), "chain");
    ASSERT_FALSE(lane.empty());
    EXPECT_EQ(processor.namEngineVoiceCount(lane.front()), stereo ? 1 : 2);
    ASSERT_TRUE(waitForChainLoaded(processor));
    EXPECT_FALSE(processor.getLastChainEditMute().waitedOnLoads);
  }
  EXPECT_EQ(processor.downloads.load(), 3);
}

TEST(SharedRigTest, VoiceOrOversamplingDriftKeepsCurrentChainAndControls) {
  RigProcessor processor;
  processor.setPlayConfigDetails(2, 2, 48000, 512);
  processor.prepareToPlay(48000, 512);
  seedStereoChains(processor, {"playing"}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  const auto original = laneOf(processor.getChainState(-1), "chain");
  auto* bass = processor.parameters.getParameter("toneBass");
  auto apply = prepareAmp(processor, false, false);
  ASSERT_TRUE(bool(apply));
  processor.setInputMode(TONE3000Processor::InputMode::DualMono);
  bass->setValueNotifyingHost(0.75f);
  EXPECT_FALSE(apply(processor));
  EXPECT_EQ(laneOf(processor.getChainState(-1), "chain"), original);
  EXPECT_NEAR(bass->getValue(), 0.75f, 0.001f);
  EXPECT_FALSE(processor.isChainEditFadeHeld());

  auto second = prepareAmp(processor, false, false);
  ASSERT_TRUE(bool(second));
  auto* os = processor.parameters.getParameter("osEnabled");
  os->setValueNotifyingHost(os->getValue() < 0.5f ? 1.0f : 0.0f);
  // Even a pending host change before handleAsyncUpdate makes the build stale.
  EXPECT_FALSE(second(processor));
  EXPECT_EQ(laneOf(processor.getChainState(-1), "chain"), original);
}

TEST(SharedRigTest, CancelInterruptsStalledReadsAndLeavesNormalLoadsAvailable) {
  RigProcessor processor;
  processor.setPlayConfigDetails(2, 2, 48000, 512);
  processor.prepareToPlay(48000, 512);
  processor.stall = true;
  const auto recipe = ampRecipe(processor, false, false);
  for (int i = 0; i < 3; ++i) {
    auto request = std::make_shared<Request>();
    processor.prepareSharedRig(recipe.text, {catalogAmp}, request,
        [](auto, auto) { ADD_FAILURE() << "Cancelled rig published a completion"; });
    ASSERT_TRUE(processor.started.wait(2000));
    if (i == 2) {
      seedStereoChains(processor, {"live"}, {"right"});
      EXPECT_TRUE(waitForChainLoaded(processor, 2500));
    }
    request.reset();
    EXPECT_TRUE(processor.finished.wait(1000));
  }
  juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
  EXPECT_EQ(processor.downloads.load(), 3);
}

TEST(SharedRigTest, RefusesNonCatalogInputsAndWrongModelBeforeAnyDownload) {
  ChainTestProcessor processor;
  seedStereoChains(processor, {"source"}, {});
  ASSERT_TRUE(waitForChainLoaded(processor));
  auto snapshot = processor.sharedRigSnapshot();
  auto block = snapshot.getChildWithName("ChainBlocks").getChild(0);
  const auto values = settings(processor);
  Recipe rig;
  ASSERT_TRUE(encode({"Cab", {}, {}}, snapshot, values, rig).wasOk());
  for (const auto* json : {R"({"local":true})", R"({"is_public":false})"}) {
    block.setProperty("toneJson", json, nullptr);
    Recipe rejected;
    EXPECT_TRUE(encode({"Cab", {}, {}}, snapshot, values, rejected).failed());
  }
  const auto request = std::make_shared<Request>();
  int failures = 0;
  auto reject = [&](const juce::String& error, TONE3000Processor::RigAction action) {
    EXPECT_TRUE(error.isNotEmpty());
    EXPECT_FALSE(bool(action));
    ++failures;
  };
  processor.prepareSharedRig(rig.text, {}, request, reject);
  processor.prepareSharedRig(rig.text,
      {R"({"id":1,"format":"ir","models":[{"id":100,"model_url":"file:///cab.wav"}]})"},
      request, reject);
  processor.prepareSharedRig(rig.text,
      {R"({"id":1,"format":"ir","models":[{"id":101,"model_url":"https://www.tone3000.com/api/v1/models/101/download/foo.wav"}]})"},
      request, reject);
  EXPECT_EQ(failures, 3);
  EXPECT_EQ(laneOf(processor.getChainState(-1), "chain").front(), "source");
  EXPECT_TRUE(officialDownload("https://www.tone3000.com/api/v1/models/100/download/cab.wav", 100));
  EXPECT_FALSE(officialDownload("https://example.org/api/v1/models/100/download/cab.wav", 100));
  EXPECT_FALSE(officialDownload("https://www.tone3000.com/api/v1/models/101/download/cab.wav", 100));
}

}  // namespace
