#include "chain_test_helpers.h"
#include "json.hpp"
#include <limits>

namespace {

// Both captures are the actual A2 fixture. Alter only the output scale in
// each tier of the second, so the exact polarity-corrected mix is known.
juce::ValueTree fixture(double scale) {
  auto block = makeNamBlockTree("amp", 7, 100);
  auto tone = juce::JSON::parse(block["toneJson"].toString());
  auto models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Gain 2","model_url":"file:///missing/a.nam"},
    {"id":101,"name":"Atlas Gain 8","model_url":"file:///missing/b.nam"}
  ])");
  tone.getDynamicObject()->setProperty("models", models);
  block.setProperty("toneJson", juce::JSON::toString(tone), nullptr);

  auto model = nlohmann::json::parse(testFile("a2-amp-test.nam").loadFileAsString().toStdString());
  for (auto& tier : model["config"]["submodels"]) {
    auto& output = tier["model"]["weights"].back();
    output = output.get<double>() * scale;
    tier["model"]["config"]["head_scale"] = output;
  }
  const auto bytes = model.dump();
  juce::ValueTree cached("CachedModel");
  cached.setProperty("modelId", 101, nullptr);
  cached.setProperty("data", juce::MemoryBlock(bytes.data(), bytes.size()), nullptr);
  block.getChildWithName("ModelCache").appendChild(cached, nullptr);
  return block;
}

juce::var bank(TONE3000Processor& proc) {
  const auto state = proc.getChainState(-1);
  return state["chain"][0]["dynamicAmp"];
}

bool loaded(TONE3000Processor& proc) {
  for (int i = 0; i < 1000; ++i) {
    const auto item = proc.getChainState(-1)["chain"][0];
    if (!static_cast<bool>(item["dynamicAmp"]["loading"]) && !static_cast<bool>(item["modelLoading"]))
      return waitForChainLoaded(proc);
    juce::Thread::sleep(10);
  }
  return false;
}

class DynamicAmpTest : public ::testing::Test {
protected:
  ChainTestProcessor proc;
  juce::var models;

  void load(double scale = -0.5) {
    auto block = fixture(scale);
    models = juce::JSON::parse(block["toneJson"].toString())["models"];
    juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
    lane.appendChild(block, nullptr);
    snapshot.appendChild(lane, nullptr);
    proc.setPlayConfigDetails(2, 2, kFs, 512);
    proc.prepareToPlay(kFs, 512);
    proc.restoreFromTree(snapshot);
    ASSERT_TRUE(waitForChainLoaded(proc));
    // Collapse the catalog metadata to its active model, leaving both files
    // cached. The bank must independently retain the other file at save.
    ASSERT_TRUE(proc.switchModel("amp", 100, models[0]));
    ASSERT_TRUE(loaded(proc));
    ASSERT_EQ(proc.getChainState(-1)["chain"][0]["tone"]["models"].size(), 1);
    ASSERT_FALSE(static_cast<bool>(bank(proc)["enabled"]));
    ASSERT_TRUE(proc.setDynamicAmp("amp", models, ""));
    ASSERT_TRUE(loaded(proc));
  }
};

TEST_F(DynamicAmpTest, WeightRampRunsBothEnginesAcrossShortAndPartialSlices) {
  const auto raw = fixture(1.0);
  models = juce::JSON::parse(raw["toneJson"].toString())["models"];
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  const auto config = nlohmann::json::parse(testFile("a2-amp-test.nam").loadFileAsString().toStdString());
  const auto engine = [&]() {
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(nam::get_dsp(config));
    return std::make_unique<NamEngine>(std::move(instances), 1);
  };
  auto anchor = engine();
  DynamicAmp::Engines extras;
  extras[1] = engine();
  DynamicAmp amp(std::move(extras), settings);
  amp.prepare(127, kFs);
  juce::LinearSmoothedValue<float> level;
  juce::AudioBuffer<float> audio(2, 2048);
  int anchorFrames = 0, otherFrames = 0;
  // Isolate the mixer by supplying known outputs for both captures.
  auto render = [&](juce::AudioBuffer<float>& slice, NamEngine& current,
                    juce::LinearSmoothedValue<float>&) {
    const bool first = &current == anchor.get();
    (first ? anchorFrames : otherFrames) += slice.getNumSamples();
    for (int ch = 0; ch < 2; ++ch)
      std::fill_n(slice.getWritePointer(ch), slice.getNumSamples(), first ? 0.0f : 1.0f);
  };
  audio.clear();
  ASSERT_TRUE(amp.process(audio, *anchor, level, render));
  EXPECT_EQ(otherFrames, 2048);
  EXPECT_EQ(audio.getMagnitude(0, 0, 2048), 0.0f);
  settings.position[0] = 1.0f;
  amp.setPosition(settings);
  ASSERT_TRUE(amp.process(audio, *anchor, level, render));
  EXPECT_EQ(anchorFrames, 4096);
  EXPECT_EQ(otherFrames, 4096);
  for (int n = 0; n < audio.getNumSamples(); ++n) {
    EXPECT_NEAR(audio.getSample(0, n), std::min(1.0f, (n + 1) / 1440.0f), 3.0e-5f);
    EXPECT_EQ(audio.getSample(0, n), audio.getSample(1, n));
  }
}

TEST_F(DynamicAmpTest, RealA2EndpointsAndMidpointCorrectPolarityAndKeepAnchorWarm) {
  ASSERT_NO_FATAL_FAILURE(load());
  ASSERT_TRUE(static_cast<bool>(bank(proc)["enabled"])) << bank(proc)["error"].toString();
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "bass", 0.5));
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "gain", std::numeric_limits<double>::quiet_NaN()));

  const auto signal = makeNoise(65536, 149, 0.03f);
  auto level = [&]() {
    const auto out = processStereo(proc, signal).first;
    double sum = 0;
    for (size_t i = 32768; i < out.size(); ++i)
      sum += out[i] * out[i];
    return std::sqrt(sum);
  };
  const double reference = level();
  ASSERT_GT(reference, 1.0e-5);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 1.0));
  EXPECT_NEAR(level() / reference, 0.5, 0.01);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_NEAR(level() / reference, 0.75, 0.01);
  letAudioGoIdle();
  ASSERT_TRUE(proc.setDynamicAmp("amp", juce::Array<juce::var>{}, ""));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["enabled"]));
  EXPECT_NEAR(level() / reference, 1.0, 0.01);
}

TEST_F(DynamicAmpTest, SilentCaptureFailsWithoutDroppingThePlayingEngine) {
  ASSERT_NO_FATAL_FAILURE(load(0.0));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["enabled"]));
  EXPECT_TRUE(bank(proc)["error"].toString().isNotEmpty());
  EXPECT_FALSE(proc.setDynamicAmp("amp", juce::Array<juce::var>{models[0], models[0]}, "gain"));
  const auto out = processStereo(proc, makeNoise(16384, 23, 0.03f)).first;
  EXPECT_GT(*std::max_element(out.begin(), out.end()), 1.0e-5f);
}

TEST_F(DynamicAmpTest, UndoRedoAndOfflineProjectRetainCapturedRangeAndPosition) {
  ASSERT_NO_FATAL_FAILURE(load());
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.625));
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 0.0f, 1.0e-6f);
  ASSERT_TRUE(proc.redoChain());
  ASSERT_TRUE(loaded(proc));
  juce::MemoryBlock state;
  proc.getStateInformation(state);
  ChainTestProcessor copy;
  copy.setPlayConfigDetails(2, 2, kFs, 512);
  copy.prepareToPlay(kFs, 512);
  copy.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  ASSERT_TRUE(loaded(copy));
  const auto restored = bank(copy);
  ASSERT_TRUE(static_cast<bool>(restored["enabled"])) << restored["error"].toString();
  ASSERT_EQ(restored["axes"].size(), 1);
  EXPECT_EQ(restored["models"].size(), 2);
  EXPECT_NEAR(static_cast<float>(restored["axes"][0]["min"]), 0.2f, 1.0e-6f);
  EXPECT_NEAR(static_cast<float>(restored["axes"][0]["max"]), 0.8f, 1.0e-6f);
  EXPECT_NEAR(static_cast<float>(restored["axes"][0]["value"]), 0.625f, 1.0e-6f);
}

TEST_F(DynamicAmpTest, MidiCcSelectsMeasuredControlAndCoalescesBursts) {
  ASSERT_NO_FATAL_FAILURE(load());
  ASSERT_TRUE(proc.midiMapper.setCcMapping("dynamicGain", 14));
  juce::MidiBuffer midi;
  for (int v : {100, 38})
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 14, v), 0);
  juce::AudioBuffer<float> buffer(2, 512);
  buffer.clear();
  proc.processBlock(buffer, midi);
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 38.0f / 127.0f, 1.0e-6f);
}

TEST_F(DynamicAmpTest, PresetBackupCarriesCustomMapAndOnlyReferencedFiles) {
  struct Temp {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("t3k-amp-test-" + juce::Uuid().toString());
    ~Temp() { dir.deleteRecursively(); }
  } temp;
  proc.setPresetStoreForTesting(temp.dir.getChildFile("source"));
  ASSERT_NO_FATAL_FAILURE(load());
  for (int i = 0; i < 2; ++i) {
    auto values = juce::JSON::parse(i == 0 ? R"({"mid":0.2,"depth":0.1})"
                                          : R"({"mid":0.6,"depth":0.9})");
    models[i].getDynamicObject()->setProperty("dynamicValues", values);
  }
  ASSERT_TRUE(proc.setDynamicAmp("amp", models, "custom"));
  ASSERT_TRUE(loaded(proc));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "depth", 0.3));
  ASSERT_TRUE(proc.savePreset("Bank").isObject());
  const auto archive = temp.dir.getChildFile("backup.zip");
  ASSERT_TRUE(proc.presetStoreForTransfer().exportBackup(archive).wasOk());
  ChainTestProcessor copy;
  copy.setPresetStoreForTesting(temp.dir.getChildFile("destination"));
  auto store = copy.presetStoreForTransfer();
  ASSERT_TRUE(store.importPresets(archive).wasOk());
  const auto list = store.list();
  ASSERT_EQ(list.size(), 1u);
  const auto block = store.load(list.front().id).getChildWithName("ChainSnapshot")
                         .getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(block.getChildWithName("ModelCache").getNumChildren(), 2);
  copy.setPlayConfigDetails(2, 2, kFs, 512);
  copy.prepareToPlay(kFs, 512);
  ASSERT_TRUE(copy.loadPreset(list.front().id));
  ASSERT_TRUE(loaded(copy));
  const auto restored = bank(copy);
  ASSERT_EQ(restored["axes"].size(), 2);
  EXPECT_FALSE(static_cast<bool>(restored["rectangular"]));
  EXPECT_EQ(restored["manualAxis"].toString(), "custom");
  EXPECT_NEAR(static_cast<float>(restored["axes"][1]["value"]), 0.3f, 1.0e-6f);

  ASSERT_TRUE(proc.setDynamicAmp("amp", juce::Array<juce::var>{}, ""));
  const auto off = proc.savePreset("Single");
  const auto single = proc.presetStoreForTransfer().load(off["id"].toString())
                          .getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(single.getChildWithName("ModelCache").getNumChildren(), 1);
  EXPECT_FALSE(single.getChildWithName("DynamicAmp").isValid());
}
}  // namespace
