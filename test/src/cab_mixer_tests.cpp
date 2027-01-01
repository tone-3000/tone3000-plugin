#include "chain_test_helpers.h"

#include <limits>
#include <memory>

// Exercise the real asynchronous loader in specific orders. Only the test
// target grants access, and all block state stays behind the chain lock.
struct CabMixerTestAccess {
  static juce::CriticalSection& mutex(TONE3000Processor& proc) { return proc.chainMutex; }
  static ChainBlock& block(TONE3000Processor& proc) { return *proc.findBlockById("cab"); }

  static bool waitForLoads(TONE3000Processor& proc) {
    // Includes workers that lost their token and no longer report "loading".
    for (int i = 0; i < 1000; ++i) {
      if (proc.loadingThreadPool.getNumJobs() == 0) return true;
      juce::Thread::sleep(10);
    }
    return false;
  }

  static void restoreBWhileAPlays(TONE3000Processor& proc) {
    std::unique_ptr<t3k::CabMixer> retired;
    juce::ScopedLock lock(mutex(proc));
    auto& cab = block(proc);
    retired = std::move(cab.cabMixer);
    proc.restoreCabB(cab);
  }
};

namespace {

using Params = t3k::CabSettings;
constexpr int kBlock = 512;

std::unique_ptr<ChainTestProcessor> rig(const char* file = "cab-ir-test.wav") {
  auto proc = std::make_unique<ChainTestProcessor>();
  proc->setPlayConfigDetails(2, 2, kFs, kBlock);
  proc->prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("cab", 1, 100, file), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc->restoreFromTree(snapshot);
  EXPECT_TRUE(waitForChainLoaded(*proc));
  proc->prepareToPlay(kFs, kBlock);
  return proc;
}

juce::var mixer(TONE3000Processor& proc, const std::string& id = "cab") {
  const auto state = proc.getChainState(-1);
  for (const auto& item : *state["chain"].getArray())
    if (item["blockId"].toString().toStdString() == id) return item["cabMixer"];
  return {};
}

bool ready(TONE3000Processor& proc, const std::string& id = "cab") {
  for (int i = 0; i < 1000; ++i) {
    const auto state = mixer(proc, id);
    if (state.isObject() && !static_cast<bool>(state["loading"]))
      return static_cast<bool>(state["active"]) && !static_cast<bool>(state["failed"]);
    juce::Thread::sleep(10);
  }
  return false;
}

bool loadB(TONE3000Processor& proc, const juce::URL& file) {
  const auto target = proc.localToneTarget("cab");
  return target && proc.loadCabB(*target, file);
}

TEST(CabMixerTest, PickerCannotReplaceBAfterRecallWithIdenticalBlockAndModelIds) {
  juce::TemporaryFile temp;
  ASSERT_TRUE(temp.getFile().createDirectory().wasOk());
  auto proc = rig();
  proc->setPresetStoreForTesting(temp.getFile());
  const auto id = proc->savePreset("Cab picker")["id"].toString();
  ASSERT_TRUE(id.isNotEmpty());
  const auto before = proc->localToneTarget("cab");
  ASSERT_TRUE(before);
  ASSERT_TRUE(proc->loadPreset(id));
  ASSERT_TRUE(waitForChainLoaded(*proc));
  const auto after = proc->localToneTarget("cab");
  ASSERT_TRUE(after);
  EXPECT_EQ(before->toneId, after->toneId);
  EXPECT_EQ(before->modelId, after->modelId);
  EXPECT_NE(before->generation, after->generation);

  const juce::URL wav(testFile("cab-ir-test-2.wav"));
  EXPECT_FALSE(proc->loadCabB(*before, wav));
  EXPECT_FALSE(static_cast<bool>(mixer(*proc)["loading"]));
  ASSERT_TRUE(proc->loadCabB(*after, wav));
  ASSERT_TRUE(ready(*proc));
}

TEST(CabMixerTest, ParallelBlendMatchesTwoIndependentIRsAndMonoKeepsHardPannedCabs) {
  auto a = rig();
  auto b = rig("cab-ir-test-2.wav");
  auto pair = rig();
  ASSERT_TRUE(loadB(*pair, juce::URL(testFile("cab-ir-test-2.wav"))));
  ASSERT_TRUE(ready(*pair));
  ASSERT_TRUE(pair->setBlockParam("cab", "cabBlend", 0.25));
  const auto noise = makeNoise(180 * kBlock, 239, 0.1f);
  auto left = processStereo(*a, noise).first;
  auto right = processStereo(*b, noise).first;
  ASSERT_GT(settledMaxChannelDiff(left, right), 1.0e-4f);
  std::vector<float> reference(noise.size());
  for (size_t i = 0; i < reference.size(); ++i) {
    left[i] *= 0.75f;
    right[i] *= 0.25f;
    reference[i] = left[i] + right[i];
  }
  const auto mixed = processStereo(*pair, noise);
  EXPECT_LT(settledMaxChannelDiff(mixed.first, reference), 2.0e-5f);
  EXPECT_EQ(mixed.first, mixed.second);

  ASSERT_TRUE(pair->setBlockParam("cab", "cabAPan", 0.0));
  ASSERT_TRUE(pair->setBlockParam("cab", "cabBPan", 1.0));
  EXPECT_TRUE(static_cast<bool>(pair->getChainState(-1)["stereoIrActive"]));
  const auto split = processStereo(*pair, noise);
  EXPECT_GT(settledMaxChannelDiff(split.first, split.second), 1.0e-4f);
  EXPECT_LT(settledMaxChannelDiff(split.first, left), 2.0e-5f);
  EXPECT_LT(settledMaxChannelDiff(split.second, right), 2.0e-5f);
  letAudioGoIdle();
  ASSERT_TRUE(pair->setBlockIrStereo("cab", false));
  // The switch resets both IRs. The downstream per-channel DC blockers
  // still hold the split signal. Drain them as in IrStereoTest, including
  // on arm64 where one second of driven audio alone can leave a residual.
  processStereo(*pair, std::vector<float>(100 * kBlock, 0.0f));
  const auto mono = processStereo(*pair, noise);
  EXPECT_EQ(settledMaxChannelDiff(mono.first, mono.second), 0.0f);
  EXPECT_LT(settledMaxChannelDiff(mono.first, reference), 2.0e-5f);
  EXPECT_GT(settledMaxChannelDiff(mono.first, split.first), 1.0e-4f);
  EXPECT_GT(settledMaxChannelDiff(mono.second, split.second), 1.0e-4f);
}

TEST(CabMixerTest, StereoBOnMonoARespectsTheOutputRouteAndHostBlockSize) {
  auto pair = rig();
  ASSERT_TRUE(loadB(*pair, juce::URL(testFile("reverb-ir-stereo-test.wav"))));
  ASSERT_TRUE(ready(*pair));
  ASSERT_TRUE(pair->setBlockParam("cab", "cabBlend", 1.0));
  const auto noise = makeNoise(128 * 1024, 195, 0.1f);
  pair->prepareToPlay(kFs, 1024);
  EXPECT_TRUE(static_cast<bool>(pair->getChainState(-1)["stereoIrActive"]));
  const auto stereo = processStereo(*pair, noise, 1024);
  EXPECT_GT(settledMaxChannelDiff(stereo.first, stereo.second), 1.0e-3f);
  letAudioGoIdle();
  ASSERT_TRUE(pair->setBlockIrStereo("cab", false));
  pair->prepareToPlay(kFs, 128);
  const auto mono = processStereo(*pair, noise, 128);
  EXPECT_EQ(mono.first, mono.second);
  EXPECT_FALSE(static_cast<bool>(pair->getChainState(-1)["stereoIrActive"]));
}

TEST(CabMixerTest, CopyAAndInvertCancelThenClearReturnsToTheSingleIR) {
  auto proc = rig();
  ASSERT_TRUE(loadB(*proc, {}));
  ASSERT_TRUE(ready(*proc));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabBInvert", 1.0));
  const auto noise = makeNoise(180 * kBlock, 91, 0.1f);
  const auto cancelled = processStereo(*proc, noise);
  EXPECT_LT(settledMaxChannelDiff(cancelled.first, std::vector<float>(noise.size())), 1.0e-6f);
  letAudioGoIdle();
  ASSERT_TRUE(proc->clearCabB("cab"));
  EXPECT_FALSE(static_cast<bool>(mixer(*proc)["active"]));
  auto reference = rig();
  const auto actual = processStereo(*proc, noise);
  EXPECT_LT(settledMaxChannelDiff(actual.first, processStereo(*reference, noise).first), 2.0e-5f);
  EXPECT_FALSE(proc->setBlockParam("cab", "cabBlend", 1.0));
}

TEST(CabMixerTest, DelayGainPolarityAndCutsAreIndependentAcrossBlocks) {
  // Identity kernels isolate the mixer from the WAVs and the final DC blocker.
  t3k::CabMixer pair;
  pair.longB = true;
  pair.prepare(32);
  Params settings;
  settings.strips[0][Params::pan] = 0.0f;
  settings.strips[1][Params::pan] = 1.0f;
  settings.strips[1][Params::delay] = 0.1f;  // 1 ms, 48 samples at the island rate
  settings.strips[1][Params::invert] = 1.0f;
  settings.strips[1][Params::level] = 0.625f;  // +6 dB
  auto process = [&](juce::AudioBuffer<float>& input) {
    juce::dsp::AudioBlock<float> block(input);
    pair.process(block, settings, true, 1.0f, true, [](auto&, auto&, auto&) {});
  };
  juce::AudioBuffer<float> audio(2, 32);
  audio.clear();
  audio.setSample(0, 0, 1.0f);
  audio.setSample(1, 0, 1.0f);
  process(audio);
  EXPECT_FLOAT_EQ(audio.getSample(0, 0), 0.5f);
  EXPECT_FLOAT_EQ(audio.getMagnitude(1, 0, 32), 0.0f);
  audio.clear();
  process(audio);
  EXPECT_NEAR(audio.getSample(1, 16), -0.5f * juce::Decibels::decibelsToGain(6.0f), 1.0e-6f);
  EXPECT_FLOAT_EQ(audio.getMagnitude(0, 0, 32), 0.0f);

  pair.reset();
  settings = {};
  settings.strips[0][Params::pan] = 0.0f;
  settings.strips[1][Params::pan] = 1.0f;
  settings.strips[0][Params::lowCut] = 0.9f;
  settings.strips[1][Params::highCut] = 0.1f;
  for (int n = 0; n < 32; ++n) {
    for (int i = 0; i < 32; ++i) {
      audio.setSample(0, i, 1.0f);
      audio.setSample(1, i, i % 2 == 0 ? 1.0f : -1.0f);
    }
    process(audio);
  }
  EXPECT_LT(audio.getMagnitude(0, 0, 32), 1.0e-5f);
  EXPECT_LT(audio.getMagnitude(1, 0, 32), 1.0e-5f);
}

TEST(CabMixerTest, HistoryClipboardAndPresetCarryBothIRsAndEveryControl) {
  juce::TemporaryFile temp;
  ASSERT_TRUE(temp.getFile().createDirectory().wasOk());
  auto proc = rig();
  proc->setPresetStoreForTesting(temp.getFile());
  ASSERT_TRUE(loadB(*proc, juce::URL(testFile("cab-ir-test-2.wav"))));
  ASSERT_TRUE(ready(*proc));
  int n = 0;
  Params expected;
  expected.visit([&](const char* key, float& value) {
    value = static_cast<float>(++n) / 16.0f;
    EXPECT_TRUE(proc->setBlockParam("cab", key, value));
  });
  const auto check = [&](TONE3000Processor& processor, const std::string& id) {
    ASSERT_TRUE(ready(processor, id));
    const auto state = mixer(processor, id);
    EXPECT_EQ(state["name"].toString(), "cab-ir-test-2");
    expected.visit([&](const char* key, float value) {
      EXPECT_FLOAT_EQ(static_cast<float>(state[key]), value) << key;
    });
  };
  const auto saved = proc->savePreset("Dual cab");
  ASSERT_TRUE(saved.isObject());
  juce::MemoryBlock data;
  proc->getStateInformation(data);
  ASSERT_GT(data.getSize(), 4u);
  const auto tree = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                  data.getSize() - 4);
  const auto cache = tree.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks")
                        .getChild(0).getChildWithName("ModelCache");
  ASSERT_EQ(cache.getNumChildren(), 2);
  const auto embedded = cache.getChildWithProperty("modelId", t3k::CabSource::cacheId).getProperty("data");
  ASSERT_NE(embedded.getBinaryData(), nullptr);
  juce::MemoryBlock wav;
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").loadFileAsData(wav));
  EXPECT_TRUE(*embedded.getBinaryData() == wav);

  auto restored = rig();
  restored->setStateInformation(data.getData(), static_cast<int>(data.getSize()));
  ASSERT_TRUE(waitForChainLoaded(*restored));
  check(*restored, "cab");
  ASSERT_TRUE(proc->clearCabB("cab"));
  ASSERT_TRUE(proc->undoChain());
  ASSERT_TRUE(waitForChainLoaded(*proc));
  check(*proc, "cab");
  ASSERT_TRUE(proc->redoChain());
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_FALSE(static_cast<bool>(mixer(*proc)["active"]));
  ASSERT_TRUE(proc->loadPreset(saved["id"].toString()));
  ASSERT_TRUE(waitForChainLoaded(*proc));
  check(*proc, "cab");
  ASSERT_TRUE(proc->copyChainBlock("cab"));
  const auto pasted = proc->pasteChainBlock("left", 1);
  ASSERT_FALSE(pasted.empty());
  check(*proc, pasted);
  const auto duplicate = proc->duplicateChainBlock("cab", "left", 2);
  ASSERT_FALSE(duplicate.empty());
  check(*proc, duplicate);
  proc.reset();
  temp.getFile().deleteRecursively();
}

TEST(CabMixerTest, ImmediateSavesDuringCabRecoveryReopenWithoutTheStash) {
  juce::TemporaryFile folder;
  ASSERT_TRUE(folder.getFile().createDirectory().wasOk());
  const juce::ScopeGuard cleanup{[&] { folder.getFile().deleteRecursively(); }};
  auto proc = rig();
  proc->setPresetStoreForTesting(folder.getFile());
  ASSERT_TRUE(loadB(*proc, juce::URL(testFile("cab-ir-test-2.wav"))));
  ASSERT_TRUE(ready(*proc));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabBlend", 0.75));
  juce::MemoryBlock wav;
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").loadFileAsData(wav));
  const auto cachedB = [](const juce::ValueTree& snapshot) {
    return snapshot.getChildWithName("ChainBlocks").getChild(0).getChildWithName("ModelCache")
        .getChildWithProperty("modelId", t3k::CabSource::cacheId);
  };
  juce::ValueTree damaged;
  for (const bool corrupt : {false, true}) {
    SCOPED_TRACE(corrupt);
    ASSERT_TRUE(proc->clearCabB("cab"));
    juce::MemoryBlock state;
    juce::String presetId;
    {
      // Neither worker can repair the cache before these saves.
      juce::ScopedLock hold(CabMixerTestAccess::mutex(*proc));
      if (corrupt) {
        proc->restoreFromTree(damaged);
      } else {
        ASSERT_TRUE(proc->undoChain());
      }
      const auto& cab = CabMixerTestAccess::block(*proc);
      ASSERT_TRUE(cab.cabLoad != nullptr);
      ASSERT_EQ(cab.modelCache.count(t3k::CabSource::cacheId), corrupt ? 1u : 0u);
      proc->getStateInformation(state);
      presetId = proc->savePreset("Restoring B")["id"].toString();
    }
    ASSERT_GT(state.getSize(), 4u);
    ASSERT_TRUE(presetId.isNotEmpty());
    const auto project = juce::ValueTree::readFromData(static_cast<const char*>(state.getData()) + 4,
                                                       state.getSize() - 4);
    const auto preset = PresetManager(folder.getFile()).load(presetId);
    if (!corrupt) {
      // Keep the content-addressed URL and byte count, damage only the WAV.
      damaged = project.getChildWithName("ChainSnapshot").createCopy();
      ASSERT_TRUE(cachedB(damaged).isValid());
      cachedB(damaged).setProperty("data", juce::var(juce::MemoryBlock(wav.getSize(), true)), nullptr);
    }
    for (const auto& saved : {project, preset}) {
      const auto snapshot = saved.getChildWithName("ChainSnapshot");
      const auto data = cachedB(snapshot).getProperty("data");
      ASSERT_NE(data.getBinaryData(), nullptr);
      EXPECT_TRUE(*data.getBinaryData() == wav);
      // Remove the local fallback from this saved copy only.
      snapshot.getChildWithName("ChainBlocks").getChild(0).getChildWithName("CabMixer")
          .setProperty("url", "urn:missing", nullptr);
      auto other = rig();
      other->restoreFromTree(snapshot);
      ASSERT_TRUE(waitForChainLoaded(*other));
      ASSERT_TRUE(ready(*other));
      EXPECT_FLOAT_EQ(float(mixer(*other)["cabBlend"]), 0.75f);
    }
    ASSERT_TRUE(ready(*proc));
  }
}

TEST(CabMixerTest, BadEmbeddedBRecoversTheLocalWavAndResavesIt) {
  auto proc = rig();
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks"), settings("CabMixer");
  auto block = makeIrBlockTree("cab", 1, 100);
  juce::TemporaryFile local(".wav");
  const auto& file = local.getFile();
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").copyFileTo(file));
  settings.setProperty("url", juce::URL(file).toString(false), nullptr);
  block.appendChild(settings, nullptr);
  juce::ValueTree bad("CachedModel");
  bad.setProperty("modelId", t3k::CabSource::cacheId, nullptr);
  bad.setProperty("data", juce::var(juce::MemoryBlock("bad", 3)), nullptr);
  block.getChildWithName("ModelCache").appendChild(bad, nullptr);
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc->restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  ASSERT_TRUE(ready(*proc));
  juce::MemoryBlock state, wav;
  ASSERT_TRUE(file.loadFileAsData(wav));
  proc->getStateInformation(state);
  ASSERT_GT(state.getSize(), 4u);
  const auto saved = juce::ValueTree::readFromData(static_cast<const char*>(state.getData()) + 4,
                                                   state.getSize() - 4);
  const auto data = saved.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks")
                        .getChild(0).getChildWithName("ModelCache")
                        .getChildWithProperty("modelId", t3k::CabSource::cacheId).getProperty("data");
  ASSERT_NE(data.getBinaryData(), nullptr);
  EXPECT_TRUE(*data.getBinaryData() == wav);
}

TEST(CabMixerTest, PostSpreadCentresHardPansAndReportsTheEffectiveRoute) {
  auto proc = rig();
  ASSERT_TRUE(loadB(*proc, {}));
  ASSERT_TRUE(ready(*proc));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabAPan", 1.0));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabBPan", 1.0));
  EXPECT_TRUE(static_cast<bool>(mixer(*proc)["panEnabled"]));
  proc->parameters.getParameter("spreadEnabled")->setValueNotifyingHost(1.0f);
  EXPECT_FALSE(static_cast<bool>(mixer(*proc)["panEnabled"]));
  const auto noise = makeNoise(180 * kBlock, 239, 0.1f);
  const auto output = processStereo(*proc, noise);
  EXPECT_GT(settledMaxChannelDiff(output.first, std::vector<float>(noise.size())), 1.0e-4f);
  letAudioGoIdle();
  proc->setSpreadPre(true);
  EXPECT_TRUE(static_cast<bool>(mixer(*proc)["panEnabled"]));
  EXPECT_FLOAT_EQ(static_cast<float>(mixer(*proc)["cabAPan"]), 1.0f);
}

TEST(CabMixerTest, MissingRestoredBPlaysUnmodifiedAEvenAtFullB) {
  auto reference = rig();
  auto proc = rig();
  juce::TemporaryFile missing(".wav");
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks"), settings("CabMixer");
  auto block = makeIrBlockTree("cab", 1, 100);
  settings.setProperty("url", juce::URL(missing.getFile()).toString(false), nullptr);
  settings.setProperty("cabBlend", 1.0f, nullptr);
  settings.setProperty("cabALevel", 0.0f, nullptr);
  block.appendChild(settings, nullptr);
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc->restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_FALSE(ready(*proc));
  const auto state = mixer(*proc);
  EXPECT_TRUE(static_cast<bool>(state["failed"]));
  EXPECT_FALSE(static_cast<bool>(state["active"]));
  EXPECT_FLOAT_EQ(static_cast<float>(state["cabBlend"]), 1.0f);
  const auto noise = makeNoise(180 * kBlock, 239, 0.1f);
  EXPECT_LT(settledMaxChannelDiff(processStereo(*reference, noise).first,
                                  processStereo(*proc, noise).first), 2.0e-5f);
}

TEST(CabMixerTest, CopyAPinsItsWavBeforeAnImmediateToneSwap) {
  auto proc = rig();
  // Delay all worker cache reads until retoneBlock has cleared the old A.
  // Even a replacement that reuses A's model id must leave B's bytes alone.
  juce::TemporaryFile wav(".wav");
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").copyFileTo(wav.getFile()));
  auto replacement = juce::JSON::parse(R"({"id":2,"title":"Replacement","format":"ir",
                                          "models":[{"id":100,"name":"new cab"}]})");
  replacement["models"][0].getDynamicObject()->setProperty(
      "model_url", juce::URL(wav.getFile()).toString(false));
  {
    juce::ScopedLock hold(CabMixerTestAccess::mutex(*proc));
    ASSERT_TRUE(loadB(*proc, {}));
    ASSERT_TRUE(proc->swapTone("cab", juce::JSON::toString(replacement)));
    EXPECT_TRUE(static_cast<bool>(mixer(*proc)["loading"]));
  }
  ASSERT_TRUE(ready(*proc));
  for (int i = 0; i < 1000 && static_cast<bool>(proc->getChainState(-1)["chain"][0]["modelLoading"]); ++i)
    juce::Thread::sleep(10);
  const auto item = proc->getChainState(-1)["chain"][0];
  ASSERT_TRUE(static_cast<bool>(item["loaded"]));
  ASSERT_FALSE(static_cast<bool>(item["modelLoading"]));
  EXPECT_EQ(item["tone"]["title"].toString(), "Replacement");
  EXPECT_EQ(item["cabMixer"]["name"].toString(), "cab");

  juce::MemoryBlock original, next;
  ASSERT_TRUE(testFile("cab-ir-test.wav").loadFileAsData(original));
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").loadFileAsData(next));
  juce::ScopedLock lock(CabMixerTestAccess::mutex(*proc));
  const auto& cache = CabMixerTestAccess::block(*proc).modelCache;
  const auto& a = cache.at(100);
  const auto& b = cache.at(t3k::CabSource::cacheId);
  EXPECT_TRUE(juce::MemoryBlock(a.data(), a.size()) == next);
  EXPECT_TRUE(juce::MemoryBlock(b.data(), b.size()) == original);
}

TEST(CabMixerTest, InPlaceAuditionKeepsOnlyCommittedCabBOnCancelAndConfirm) {
  juce::TemporaryFile wav(".wav");
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").copyFileTo(wav.getFile()));
  auto tone = juce::JSON::parse(R"({"id":2,"title":"Audition","format":"ir",
                                  "models":[{"id":200,"name":"other"}]})");
  tone["models"][0].getDynamicObject()->setProperty("model_url", juce::URL(wav.getFile()).toString(false));
  const auto audition = juce::JSON::toString(tone);
  juce::MemoryBlock originalB;
  ASSERT_TRUE(wav.getFile().loadFileAsData(originalB));
  const auto noise = makeNoise(180 * kBlock, 239, 0.1f);
  const auto first = processStereo(*rig(), noise).first;
  const auto second = processStereo(*rig("cab-ir-test-2.wav"), noise).first;
  ASSERT_GT(settledMaxChannelDiff(first, second), 1.0e-4f);
  // Invert B so even a confirmed A using the same WAV sounds different.
  auto invertedB = second;
  for (auto& sample : invertedB) sample = -sample;

  juce::TemporaryFile presets;
  ASSERT_TRUE(presets.getFile().createDirectory().wasOk());
  const auto checkSaves = [&](TONE3000Processor& proc, int expectedTone) {
    const auto check = [&](const juce::ValueTree& root) {
      const auto block = root.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
      EXPECT_EQ(static_cast<int>(block["toneId"]), expectedTone);
      const auto embedded = block.getChildWithName("ModelCache")
                                .getChildWithProperty("modelId", t3k::CabSource::cacheId).getProperty("data");
      ASSERT_NE(embedded.getBinaryData(), nullptr);
      EXPECT_TRUE(*embedded.getBinaryData() == originalB);
    };
    juce::MemoryBlock state;
    proc.getStateInformation(state);
    ASSERT_GT(state.getSize(), 4u);
    check(juce::ValueTree::readFromData(static_cast<const char*>(state.getData()) + 4, state.getSize() - 4));
    const auto saved = proc.savePreset("Audition");
    ASSERT_TRUE(saved.isObject());
    check(PresetManager(presets.getFile()).load(saved["id"].toString()));
  };

  enum class Pending { add, replace, restore };
  for (auto pending : {Pending::add, Pending::replace, Pending::restore}) {
    for (bool confirm : {false, true}) {
      SCOPED_TRACE(::testing::Message() << "pending=" << static_cast<int>(pending) << " confirm=" << confirm);
      const bool paired = pending != Pending::add;
      auto proc = rig();
      if (pending == Pending::restore) proc->setPresetStoreForTesting(presets.getFile());
      if (paired) {
        ASSERT_TRUE(loadB(*proc, juce::URL(testFile("cab-ir-test-2.wav"))));
        ASSERT_TRUE(ready(*proc));
        ASSERT_TRUE(proc->setBlockParam("cab", "cabBlend", 1.0));
        ASSERT_TRUE(proc->setBlockParam("cab", "cabBInvert", 1.0));
      }
      {
        // Keep the worker behind the audition's snapshot of the original B.
        juce::ScopedLock hold(CabMixerTestAccess::mutex(*proc));
        if (pending == Pending::restore) {
          // Undo Clear starts B with only the stash URL and its settings.
          auto& cache = CabMixerTestAccess::block(*proc).modelCache;
          ASSERT_EQ(cache.erase(t3k::CabSource::cacheId), 1u);
          CabMixerTestAccess::restoreBWhileAPlays(*proc);
        } else {
          ASSERT_TRUE(loadB(*proc, juce::URL(testFile("cab-ir-test.wav"))));
        }
        ASSERT_TRUE(proc->beginAudition(audition, "cab"));
      }
      ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
      EXPECT_EQ(static_cast<bool>(mixer(*proc)["active"]), paired);
      // A delayed picker result must not replace the committed B during a preview.
      EXPECT_FALSE(loadB(*proc, juce::URL(testFile("cab-ir-test.wav"))));
      if (pending == Pending::restore) checkSaves(*proc, 1);
      ASSERT_TRUE(confirm ? proc->commitAudition() : proc->cancelAudition());
      ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
      if (pending == Pending::restore) checkSaves(*proc, confirm ? 2 : 1);
      const auto item = proc->getChainState(-1)["chain"][0];
      ASSERT_TRUE(static_cast<bool>(item["loaded"]));
      EXPECT_EQ(static_cast<int>(item["tone"]["id"]), confirm ? 2 : 1);
      const auto cab = item["cabMixer"];
      EXPECT_EQ(static_cast<bool>(cab["active"]), paired);
      EXPECT_EQ(cab["name"].toString(), paired ? "cab-ir-test-2" : "");
      {
        juce::ScopedLock lock(CabMixerTestAccess::mutex(*proc));
        const auto& cache = CabMixerTestAccess::block(*proc).modelCache;
        const auto it = cache.find(t3k::CabSource::cacheId);
        ASSERT_EQ(it != cache.end(), paired);
        if (paired)
          EXPECT_TRUE(juce::MemoryBlock(it->second.data(), it->second.size()) == originalB);
      }
      const auto& expected = paired ? invertedB : (confirm ? second : first);
      EXPECT_LT(settledMaxChannelDiff(processStereo(*proc, noise).first, expected), 2.0e-5f);
    }
  }
  presets.getFile().deleteRecursively();
}

TEST(CabMixerTest, NamPreviewKeepsCabBOnReturnToIrAndOnImmediateSaveAfterCancel) {
  juce::TemporaryFile nam(".nam"), wav(".wav");
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(nam.getFile()));
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").copyFileTo(wav.getFile()));
  const auto audition = [](const juce::ValueTree& block, const juce::File& file) {
    auto tone = juce::JSON::parse(block["toneJson"].toString());
    tone["models"][0].getDynamicObject()->setProperty("model_url", juce::URL(file).toString(false));
    return juce::JSON::toString(tone);
  };
  const auto amp = audition(makeNamBlockTree("cab", 2, 200), nam.getFile());
  const auto otherCab = audition(makeIrBlockTree("cab", 3, 300, "cab-ir-test-2.wav"), wav.getFile());
  for (bool cancel : {false, true}) {
    SCOPED_TRACE(cancel);
    auto proc = rig();
    ASSERT_TRUE(loadB(*proc, {}));
    ASSERT_TRUE(ready(*proc));
    ASSERT_TRUE(proc->setBlockParam("cab", "cabBlend", 0.75));
    ASSERT_TRUE(proc->beginAudition(amp, "cab"));
    ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
    {
      juce::ScopedLock lock(CabMixerTestAccess::mutex(*proc));
      ASSERT_EQ(CabMixerTestAccess::block(*proc).type, ChainBlockType::NAM);
    }

    if (cancel) {
      juce::MemoryBlock state;
      {
        // Save while the NAM engine is still live and both IRs are queued.
        juce::ScopedLock hold(CabMixerTestAccess::mutex(*proc));
        ASSERT_TRUE(proc->cancelAudition());
        proc->getStateInformation(state);
      }
      ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
      proc = rig();
      proc->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    } else {
      ASSERT_TRUE(proc->beginAudition(otherCab, "cab"));
      ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
      ASSERT_TRUE(proc->commitAudition());
    }
    ASSERT_TRUE(CabMixerTestAccess::waitForLoads(*proc));
    EXPECT_TRUE(ready(*proc));
    EXPECT_EQ(int(proc->getChainState(-1)["chain"][0]["tone"]["id"]), cancel ? 1 : 3);
    EXPECT_EQ(mixer(*proc)["name"].toString(), "cab");
    EXPECT_FLOAT_EQ(float(mixer(*proc)["cabBlend"]), 0.75f);
  }
}

TEST(CabMixerTest, LateRestoreMutesAudibleAWithoutReleasingAConcurrentSwap) {
  auto proc = rig();
  ASSERT_TRUE(loadB(*proc, juce::URL(testFile("cab-ir-test-2.wav"))));
  ASSERT_TRUE(ready(*proc));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabBlend", 1.0));
  processStereo(*proc, makeSine(12 * kBlock, 250.0, 0.1f));

  // Recreate the second half of a paste where A landed first and the
  // structural mute has already been released. Feed short callbacks until
  // the B worker requests the wet mute, then overlap A's own request.
  CabMixerTestAccess::restoreBWhileAPlays(*proc);
  const auto tick = makeSine(16, 250.0, 0.1f);
  bool fading = false;
  for (int i = 0; i < 5000; ++i) {
    processStereo(*proc, tick, 16);
    {
      juce::ScopedLock lock(CabMixerTestAccess::mutex(*proc));
      auto& block = CabMixerTestAccess::block(*proc);
      if (!block.cabLoad) break;
      if (block.cabMuteWet() && block.swapWetMuteGain.getCurrentValue() < 1.0f) {
        EXPECT_GT(block.swapWetMuteGain.getCurrentValue(), 0.0f);
        EXPECT_FALSE(block.swapFadePending.load());
        block.swapMuteWet.store(true);
        block.swapFadeDone.store(false);
        block.swapFadePending.store(true);
        fading = true;
        break;
      }
    }
    juce::Thread::sleep(1);
  }
  ASSERT_TRUE(fading);
  processStereo(*proc, makeSine(2 * kBlock, 250.0, 0.1f));
  ASSERT_TRUE(ready(*proc));
  juce::ScopedLock lock(CabMixerTestAccess::mutex(*proc));
  auto& block = CabMixerTestAccess::block(*proc);
  EXPECT_TRUE(block.swapFadePending.load());
  EXPECT_TRUE(block.swapFadeDone.load());
  EXPECT_FLOAT_EQ(block.swapWetMuteGain.getCurrentValue(), 0.0f);
  EXPECT_FLOAT_EQ(block.wetFadeGain.getCurrentValue(), 1.0f);
  block.swapFadePending.store(false);
}

TEST(CabMixerTest, BadReplacementKeepsTheOldPairAndSwapAOnlyChangesA) {
  auto proc = rig();
  ASSERT_TRUE(loadB(*proc, {}));
  ASSERT_TRUE(ready(*proc));
  ASSERT_FALSE(loadB(*proc, juce::URL(testFile("a2-amp-test.nam"))));
  juce::TemporaryFile broken(".wav");
  ASSERT_TRUE(broken.getFile().replaceWithText("bad wave"));
  ASSERT_TRUE(loadB(*proc, juce::URL(broken.getFile())));
  EXPECT_FALSE(ready(*proc));
  EXPECT_TRUE(static_cast<bool>(mixer(*proc)["active"]));
  EXPECT_TRUE(static_cast<bool>(mixer(*proc)["failed"]));
  EXPECT_FALSE(proc->setBlockParam("cab", "cabBlend", std::numeric_limits<double>::quiet_NaN()));
  ASSERT_TRUE(proc->setBlockParam("cab", "cabBDelay", 0.2));
  ASSERT_TRUE(proc->loadLocalTonePath(testFile("cab-ir-test-2.wav"), "cab").isObject());
  for (int i = 0; i < 1000 && static_cast<bool>(proc->getChainState(-1)["chain"][0]["modelLoading"]); ++i)
    juce::Thread::sleep(10);
  const auto block = proc->getChainState(-1)["chain"][0];
  EXPECT_TRUE(static_cast<bool>(block["loaded"]));
  EXPECT_FALSE(static_cast<bool>(block["modelLoading"]));
  EXPECT_TRUE(static_cast<bool>(block["tone"]["local"]));
  EXPECT_EQ(block["cabMixer"]["name"].toString(), "cab");
  EXPECT_FLOAT_EQ(static_cast<float>(block["cabMixer"]["cabBDelay"]), 0.2f);
}

}  // namespace
