#include "chain_test_helpers.h"
#include "NAM/get_dsp.h"
#include "NAM/slimmable.h"
#include "NamEngine.h"
#include "RtWorkerPool.h"

#include <cstring>

namespace {

nlohmann::json loadPair(const char* file = "a2-amp-test.nam") {
  return nlohmann::json::parse(testFile(file).loadFileAsString().toStdString());
}

// The exact old construction path. Keep it independent of the compact reader.
NamEngine referenceBank(const nlohmann::json& config, int phases, int voices) {
  NamTiers::Bank original;
  for (int i = 0; i < phases * voices; ++i)
    original.push_back(nam::get_dsp(config));
  return NamEngine(std::move(original), phases, voices);
}

}  // namespace

TEST(NamTierTest, OnlyOneSignalHistoryPerVoiceAndPhase) {
  const auto config = loadPair();
  const auto pair = NamTiers::read(config);
  ASSERT_NE(pair, nullptr);
  EXPECT_EQ(pair->weightBytes(), (1871u + 12146u) * sizeof(float));
  const size_t lite = NamTiers::historyBytes(true);
  const size_t full = NamTiers::historyBytes(false);
  EXPECT_LT(lite, full);
  // Inspect the actual built DSPs, not just the calculated payload.
  for (double size : {0.0, 1.0}) {
    const auto bank = pair->make(16, size);
    ASSERT_EQ(bank.size(), 16u);
    for (const auto& model : bank) {
      ASSERT_NE(model, nullptr);
      EXPECT_EQ(dynamic_cast<nam::SlimmableModel*>(model.get()), nullptr);
    }
  }

  auto bank = NamEngine::fromA2Tiers(config, 8, 2, 0.0);
  ASSERT_NE(bank, nullptr);
  bank->prepare(512);
  EXPECT_EQ(bank->getTierHistoryBytes(), 16 * lite);
  EXPECT_GT(16 * (lite + full) - bank->getTierHistoryBytes(), 7u * 1024 * 1024);
  ASSERT_TRUE(bank->setSlimmableSize(1.0));
  EXPECT_EQ(bank->getTierHistoryBytes(), 16 * full);
  ASSERT_TRUE(bank->setSlimmableSize(0.0));
  EXPECT_EQ(bank->getTierHistoryBytes(), 16 * lite);
  RecordProperty("old_history_bytes", std::to_string(16 * (lite + full)));
  RecordProperty("lite_history_bytes", std::to_string(16 * lite));
  RecordProperty("full_history_bytes", std::to_string(16 * full));
}

TEST(NamTierTest, InterleavedAndDualMonoStayBitExactAcrossTierChanges) {
  RtWorkerPool pool;
  pool.start(kFs, 128, 2);
  for (const char* file : {"a2-amp-test.nam", "a2-amp-cab-test.nam", "a2-am-test-2.nam"}) {
    SCOPED_TRACE(file);
    auto config = loadPair(file);
    config["metadata"]["input_level_dbu"] = 12.5;
    config["metadata"]["output_level_dbu"] = -6.25;
    config["metadata"]["loudness"] = -18.75;
    config["config"]["submodels"][0]["max_value"] = 0.375;
    auto reference = referenceBank(config, 4, 2);
    auto compact = NamEngine::fromA2Tiers(config, 4, 2, 1.0);
    ASSERT_NE(compact, nullptr);
    // A player can pick Lite while a Full bank is still preparing.
    ASSERT_TRUE(compact->needsTierSwitch(0.0));
    ASSERT_TRUE(compact->setSlimmableSize(0.0));
    ASSERT_TRUE(reference.setSlimmableSize(0.0));
    compact->prepare(251);
    reference.prepare(251);
    unsigned seed = 41;
    for (const double size : {0.0, 0.374, 0.375, 0.9, 0.0, 1.0, 0.0}) {
      SCOPED_TRACE(size);
      auto plan = compact->planTier(size);
      ASSERT_TRUE(plan.prepare());
      ASSERT_TRUE(compact->setSlimmableSize(size, &plan));
      ASSERT_TRUE(reference.setSlimmableSize(size));
      EXPECT_EQ(compact->getTierHistoryBytes(), 8u * NamTiers::historyBytes(size < 0.375));
      EXPECT_EQ(compact->getWarmupFrames(), reference.getWarmupFrames());
      EXPECT_EQ(compact->getInputLevel(), reference.getInputLevel());
      EXPECT_EQ(compact->getOutputLevel(), reference.getOutputLevel());
      EXPECT_EQ(compact->getLoudness(), reference.getLoudness());
      EXPECT_EQ(compact->getModelSampleRate(), reference.getModelSampleRate());
      for (int n : {1, 3, 64, 127, 513, 4001}) {
        juce::AudioBuffer<float> in(2, n);
        for (int c = 0; c < 2; ++c)
          in.copyFrom(c, 0, makeNoise(n, seed++, 0.2f).data(), n);
        juce::AudioBuffer<float> expected;
        expected.makeCopyOf(in);
        const auto mode = n == 3 ? NamEngine::Voices::Warming : NamEngine::Voices::Two;
        reference.process(expected, nullptr, mode);
        compact->process(in, &pool, mode);
        for (int c = 0; c < 2; ++c)
          ASSERT_EQ(std::memcmp(in.getReadPointer(c), expected.getReadPointer(c),
                                static_cast<size_t>(n) * sizeof(float)), 0)
              << "frames " << n << ", channel " << c;
        if (n == 4001)
          ASSERT_GT(in.getMagnitude(0, 0, n), 1.0e-5f);
      }
    }
  }
}

TEST(NamTierTest, RejectsBrokenInactiveWeightsAndDefersOtherModelsToCore) {
  auto config = loadPair();
  auto& children = config["config"]["submodels"];
  EXPECT_EQ(NamTiers::read(children[0]["model"]), nullptr);
  auto bad = config;
  bad["config"]["submodels"][1]["model"]["weights"].erase(0);
  EXPECT_THROW(NamEngine::fromA2Tiers(bad, 1, 1, 0.0), std::runtime_error);
  EXPECT_THROW(nam::get_dsp(bad), std::runtime_error);
  children[1]["model"]["sample_rate"] = 44100;
  EXPECT_EQ(NamTiers::read(config), nullptr);
  children.erase(1);
  children[0]["max_value"] = 1.0;
  EXPECT_EQ(NamTiers::read(config), nullptr);
  EXPECT_NE(nam::get_dsp(config), nullptr);
}

TEST(NamTierTest, PreparedTierRequiresTheSameEngineAndBufferAndIsConsumedOnce) {
  const auto config = loadPair();
  auto a = NamEngine::fromA2Tiers(config, 1, 1, 0.0);
  auto b = NamEngine::fromA2Tiers(config, 1, 1, 0.0);
  ASSERT_TRUE(a && b);
  a->prepare(64);
  b->prepare(64);
  // A failed switch must preserve the current signal history too.
  constexpr int frames = 4096;
  juce::AudioBuffer<float> actual(1, frames), expected(1, frames);
  const auto compare = [&](unsigned seed) {
    actual.copyFrom(0, 0, makeNoise(frames, seed, 0.25f).data(), frames);
    expected.copyFrom(0, 0, actual, 0, 0, frames);
    a->process(actual);
    b->process(expected);
    EXPECT_GT(expected.getMagnitude(0, 0, frames), 1.0e-5f);
    EXPECT_EQ(std::memcmp(actual.getReadPointer(0), expected.getReadPointer(0),
                          frames * sizeof(float)), 0);
  };
  compare(9);
  {
    juce::ScopedValueSetter<bool> fail(NamEngine::TierChange::failNextPreparation, true);
    ASSERT_FALSE(a->setSlimmableSize(1.0));
  }
  ASSERT_EQ(a->getSlimmableSize(), 0.0);
  compare(10);

  auto plan = a->planTier(1.0);
  EXPECT_FALSE(a->setSlimmableSize(1.0, &plan));  // unfinished
  ASSERT_TRUE(plan.prepare());
  EXPECT_FALSE(b->setSlimmableSize(1.0, &plan));
  EXPECT_EQ(b->getSlimmableSize(), 0.0);
  a->prepare(128);
  EXPECT_FALSE(a->setSlimmableSize(1.0, &plan));
  EXPECT_EQ(a->getSlimmableSize(), 0.0);
  plan = a->planTier(1.0);
  ASSERT_TRUE(plan.prepare());
  ASSERT_TRUE(a->setSlimmableSize(1.0, &plan));
  EXPECT_FALSE(a->setSlimmableSize(0.0, &plan));
  EXPECT_EQ(a->getSlimmableSize(), 1.0);
}

TEST(NamTierTest, ProcessorRestoresTheOriginalSizeOnUndoAndRedo) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);

  // The change can race the initial loader. Its final selection must win.
  ASSERT_TRUE(proc.setBlockSlimSize("amp", 1.0));
  auto check = [&](double requested) {
    ASSERT_TRUE(waitForChainLoaded(proc));
    const auto state = proc.getChainState(-1);
    const auto* blocks = state["chain"].getArray();
    ASSERT_NE(blocks, nullptr);
    ASSERT_FALSE(blocks->isEmpty());
    const auto params = blocks->getReference(0)["params"];
    ASSERT_TRUE(params.hasProperty("slimSize"));
    EXPECT_EQ(static_cast<double>(params["slimSize"]), requested);
  };
  check(1.0);
  ASSERT_TRUE(proc.undoChain());
  check(0.0);
  ASSERT_TRUE(proc.redoChain());
  check(1.0);
}
