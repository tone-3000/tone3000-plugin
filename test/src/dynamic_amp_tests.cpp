#include "chain_test_helpers.h"
#include "AppData.h"
#include "NAM/slimmable.h"
#include "json.hpp"
#include <limits>

namespace {

// Both captures are the actual A2 fixture. Alter only the output scale in
// each tier of the second, so the exact polarity-corrected mix is known.
juce::ValueTree fixture(double scale) {
  auto block = makeNamBlockTree("amp", 7, 100);
  auto tone = juce::JSON::parse(block["toneJson"].toString());
  auto models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Gain 2"},
    {"id":101,"name":"Atlas Gain 8"}
  ])");
  const auto url = juce::URL(testFile("a2-amp-test.nam")).toString(false);
  for (auto& m : *models.getArray())
    m.getDynamicObject()->setProperty("model_url", url);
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

// Simulate a preset copied from another machine whose stash is gone.
// Each test owns exactly these two previously absent filenames.
struct ImportedBank {
  juce::File temp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile("t3k-import-" + juce::Uuid().toString());
  juce::File local = t3k::appdata::root().getChildFile("LocalModels");
  juce::File files[2] = {local.getChildFile(juce::Uuid().toString() + ".nam"),
                         local.getChildFile(juce::Uuid().toString() + ".nam")};
  juce::ValueTree snapshot{"ChainSnapshot"};

  explicit ImportedBank(bool complete) {
    auto block = fixture(0.5);
    auto tone = juce::JSON::parse(block["toneJson"].toString());
    tone.getDynamicObject()->setProperty("local", true);
    const auto& models = tone["models"];
    for (int i = 0; i < 2; ++i) {
      const auto foreign = temp.getChildFile(files[i].getFileName());
      models[i].getDynamicObject()->setProperty("model_url", juce::URL(foreign).toString(false));
    }
    block.setProperty("toneJson", juce::JSON::toString(tone), nullptr);
    if (!complete)
      block.getChildWithName("ModelCache").removeChild(1, nullptr);
    juce::String error;
    auto settings = DynamicAmpSettings::make(models, "", 100, error);
    settings.position[0] = 0.625f;
    settings.write(block);
    juce::ValueTree lane("ChainBlocks");
    lane.appendChild(block, nullptr);
    snapshot.appendChild(lane, nullptr);
  }
  ~ImportedBank() {
    for (const auto& file : files)
      file.deleteFile();
    temp.deleteRecursively();
  }
};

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

  double settledLevel() {
    const auto out = processStereo(proc, makeNoise(65536, 149, 0.03f)).first;
    double sum = 0;
    for (size_t i = 32768; i < out.size(); ++i)
      sum += out[i] * out[i];
    return std::sqrt(sum);
  }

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

TEST_F(DynamicAmpTest, ChecksEveryCorrectedPairEvenWhenBothCapturesMatchTheAnchor) {
  // The two nonlinear responses x +/- 2|x| both correlate with x (0.70
  // and 0.66 on the probe), but with one another at -0.08. They must be
  // rejected even if the disagreement occurs only in one tier.
  struct Asymmetric : nam::DSP, nam::SlimmableModel {
    Asymmetric(double lite, double full, double polarity)
        : nam::DSP(1, 1, kFs), lo(lite), hi(full), sign(polarity) {}
    void SetSlimmableSize(double size) override { drive = size < 0.5 ? lo : hi; }
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int frames) override {
      for (int n = 0; n < frames; ++n) {
        const auto x = in[0][n];
        out[0][n] = sign * (x + drive * std::abs(x));
      }
    }
    double lo, hi, sign, drive = 0;
  };
  const auto engine = [](double lite, double full, double sign = 1.0) {
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(std::make_unique<Asymmetric>(lite, full, sign));
    auto result = std::make_unique<NamEngine>(std::move(instances), 1);
    result->prepare(127);
    return result;
  };
  models = juce::JSON::parse(R"([
    {"id":101,"name":"Atlas Gain 5","model_url":"file:///missing/b.nam"},
    {"id":100,"name":"Atlas Gain 2","model_url":"file:///missing/a.nam"},
    {"id":102,"name":"Atlas Gain 8","model_url":"file:///missing/c.nam"}
  ])");
  juce::String error;
  const auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  const auto check = [&](double lite, double full) {
    auto anchor = engine(0, 0);
    DynamicAmp::Engines extras;
    extras[0] = engine(2, 2);
    // Include a global polarity reversal that is safe to correct.
    extras[2] = engine(lite, full, -1.0);
    DynamicAmp amp(std::move(extras), settings);
    return amp.validateAndPrepare(*anchor, 127);
  };
  EXPECT_TRUE(check(1.5, 1.5).isEmpty());
  EXPECT_TRUE(check(-2, 1.5).isNotEmpty());
  EXPECT_TRUE(check(1.5, -2).isNotEmpty());
}

TEST_F(DynamicAmpTest, ChecksAnInteriorCaptureAgainstItsTwoNeighboursOnBothTiers) {
  struct Scaled : nam::DSP, nam::SlimmableModel {
    Scaled(double lite, double full) : nam::DSP(1, 1, kFs), lo(lite), hi(full) {}
    void SetSlimmableSize(double size) override { factor = size < 0.5 ? lo : hi; }
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int frames) override {
      for (int n = 0; n < frames; ++n) out[0][n] = factor * in[0][n];
    }
    double lo, hi, factor = 1;
  };
  const auto engine = [](double lite, double full) {
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(std::make_unique<Scaled>(lite, full));
    auto result = std::make_unique<NamEngine>(std::move(instances), 1);
    result->prepare(127);
    return result;
  };
  // The anchor is the held-out model a quarter of the way from Bass 2 to 10.
  // Correcting the reversed endpoint gives 0.75 * 1 + 0.25 * 3 = 1.5.
  models = juce::JSON::parse(R"([
    {"id":101,"name":"Atlas Bass 10","model_url":"file:///b.nam"},
    {"id":100,"name":"Atlas Bass 4"},
    {"id":102,"name":"Atlas Bass 2","model_url":"file:///c.nam"}
  ])");
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  const auto check = [&](double lite, double full) {
    auto anchor = engine(lite, full);
    DynamicAmp::Engines extras;
    extras[0] = engine(-3, -3);
    extras[2] = engine(1, 1);
    DynamicAmp amp(std::move(extras), settings);
    EXPECT_TRUE(amp.validateAndPrepare(*anchor, 127).isEmpty());
    return amp.blendCheck();
  };
  EXPECT_NEAR(check(1.5, 1.5).relativeError, 0.0, 1e-6);
  const auto mismatch = check(1.5, 2);
  EXPECT_FLOAT_EQ(mismatch.setting, 0.4f);
  EXPECT_NEAR(mismatch.relativeError, 0.25, 1e-6);
  EXPECT_NEAR(check(2, 1.5).relativeError, 0.25, 1e-6);
  models[0].getDynamicObject()->setProperty("name", "Atlas Bass 10 Gain 2");
  models[1].getDynamicObject()->setProperty("name", "Atlas Bass 4 Gain 5");
  models[2].getDynamicObject()->setProperty("name", "Atlas Bass 2 Gain 8");
  settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  EXPECT_LT(check(1.5, 2).setting, 0);
}

TEST_F(DynamicAmpTest, RestoreChecksRealA2AgainstTheSavedMiddleCapture) {
  // A 1.0x model at Gain 5 differs from the 0.75x predicted by the two
  // endpoints. Restore must retain the actual model and publish the error.
  auto block = fixture(-0.5);
  auto cache = block.getChildWithName("ModelCache");
  auto copy = cache.getChildWithProperty("modelId", 100).createCopy();
  ASSERT_TRUE(copy.isValid());
  copy.setProperty("modelId", 102, nullptr);
  cache.appendChild(copy, nullptr);
  models = juce::JSON::parse(block["toneJson"].toString())["models"];
  auto middle = models[0].clone();
  middle.getDynamicObject()->setProperty("name", "Atlas Gain 5");
  middle.getDynamicObject()->setProperty("id", 102);
  models.getArray()->add(middle);
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  settings.position[0] = 0.5f;
  settings.write(block);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.setPlayConfigDetails(2, 2, kFs, 127);
  proc.prepareToPlay(kFs, 127);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(loaded(proc));
  const auto restored = bank(proc);
  ASSERT_TRUE(restored.hasProperty("blendError")) << restored["error"].toString();
  EXPECT_NEAR(static_cast<double>(restored["blendSetting"]), 0.5, 1e-6);
  EXPECT_NEAR(static_cast<double>(restored["blendError"]), 0.25, 1e-4);
  EXPECT_EQ(restored["axes"][0]["stops"].size(), 3);
  const double level = settledLevel();
  ASSERT_GT(level, 1e-5);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.0));
  EXPECT_NEAR(settledLevel() / level, 1.0, 0.01);
}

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
  EXPECT_FALSE(bank(proc).hasProperty("blendError"));
  const auto stops = bank(proc)["axes"][0]["stops"];
  ASSERT_EQ(stops.size(), 2);
  EXPECT_FLOAT_EQ(static_cast<float>(stops[0]), 0.0f);
  EXPECT_FLOAT_EQ(static_cast<float>(stops[1]), 1.0f);
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "bass", 0.5));
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "gain", std::numeric_limits<double>::quiet_NaN()));

  const double reference = settledLevel();
  ASSERT_GT(reference, 1.0e-5);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 1.0));
  EXPECT_NEAR(settledLevel() / reference, 0.5, 0.01);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_NEAR(settledLevel() / reference, 0.75, 0.01);
  letAudioGoIdle();
  ASSERT_TRUE(proc.setDynamicAmp("amp", juce::Array<juce::var>{}, ""));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["enabled"]));
  EXPECT_NEAR(settledLevel() / reference, 1.0, 0.01);
}

TEST_F(DynamicAmpTest, DriveSweepCannotPolluteTheNextTierPolarityCheck) {
  // A fixed model keeps history across tier changes. A container resets.
  struct Fixed : nam::DSP {
    Fixed() : nam::DSP(1, 1, kFs) {}
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int frames) override {
      for (int n = 0; n < frames; ++n) {
        const auto x = in[0][n];
        out[0][n] = x + 0.6 * std::exchange(history[cursor++ % history.size()], x);
      }
    }
    std::array<double, 4096> history{};
    size_t cursor = 0;
  };
  struct Switched : Fixed, nam::SlimmableModel {
    void SetSlimmableSize(double) override { history.fill(0); }
  };
  auto engine = [](std::unique_ptr<nam::DSP> dsp) {
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(std::move(dsp));
    auto result = std::make_unique<NamEngine>(std::move(instances), 1);
    result->prepare(127);
    return result;
  };
  models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Gain 0","dynamicDrive":true},
    {"id":101,"name":"Atlas Gain 10","model_url":"file:///b.nam"}
  ])");
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  auto anchor = engine(std::make_unique<Fixed>());
  DynamicAmp::Engines extras;
  extras[1] = engine(std::make_unique<Switched>());
  DynamicAmp amp(std::move(extras), settings);
  EXPECT_TRUE(amp.validateAndPrepare(*anchor, 127).isEmpty());
  EXPECT_FALSE(amp.matchesDrive());
}

TEST_F(DynamicAmpTest, OutputTrimAloneCannotTriggerDriveMatching) {
  ASSERT_NO_FATAL_FAILURE(load());
  ASSERT_FALSE(static_cast<bool>(bank(proc)["driveMatched"]));
  const double reference = settledLevel();
  models[0].getDynamicObject()->setProperty("dynamicDrive", true);
  letAudioGoIdle();
  ASSERT_TRUE(proc.setDynamicAmp("amp", models, ""));
  ASSERT_TRUE(loaded(proc));
  const auto state = bank(proc);
  ASSERT_TRUE(static_cast<bool>(state["enabled"]));
  EXPECT_TRUE(static_cast<bool>(state["models"][0]["dynamicDrive"]));
  EXPECT_FALSE(static_cast<bool>(state["driveMatched"]));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_NEAR(settledLevel() / reference, 0.75, 0.01);
}

// An input trim in front of a real nonlinear A2 is a controlled family:
// only the endpoints are given to the matcher. The hidden middle is the
// unmodified fixture. Scale both the rechannel and every condition tap.
TEST_F(DynamicAmpTest, RecoversHiddenInputDriveOnBothTiersAndPreservesEndpoints) {
  const auto original = nlohmann::json::parse(testFile("a2-amp-test.nam").loadFileAsString().toStdString());
  auto scaled = [&](float gain) {
    auto config = original;
    for (auto& tier : config["config"]["submodels"]) {
      auto& model = tier["model"];
      const auto& layer = model["config"]["layers"][0];
      const int width = layer["channels"].get<int>();
      auto& w = model["weights"];
      int at = 0;
      auto scale = [&] {
        for (int i = 0; i < width; ++i, ++at)
          w[at] = gain * w[at].get<double>();
      };
      scale();
      for (const auto& kernel : layer["kernel_sizes"]) {
        at += width * width * kernel.get<int>() + width;
        scale();
        at += width * width + width;
      }
    }
    return config;
  };
  auto build = [&](float gain) {
    auto config = scaled(gain);
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(nam::get_dsp(config));
    auto result = std::make_unique<NamEngine>(std::move(instances), 1);
    result->prepare(127);
    return result;
  };
  models = juce::JSON::parse(R"([
    {"id":101,"name":"Atlas Gain 10","model_url":"https://test.invalid/b.nam","dynamicDrive":true},
    {"id":100,"name":"Atlas Gain 0","model_url":"https://test.invalid/a.nam"}
  ])");
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr);
  juce::ValueTree tree("Block");
  tree.setProperty("type", "nam", nullptr).setProperty("activeModelId", 100, nullptr);
  settings.position[0] = 0.5f;
  settings.write(tree);
  settings = DynamicAmpSettings::read(tree, error);
  ASSERT_NE(settings.layout, nullptr);
  auto anchor = build(0.5f);
  DynamicAmp::Engines extras;
  extras[0] = build(2.0f);
  DynamicAmp amp(std::move(extras), settings);
  ASSERT_TRUE(amp.validateAndPrepare(*anchor, 127).isEmpty());
  ASSERT_TRUE(amp.matchesDrive());
  juce::LinearSmoothedValue<float> level;
  const auto render = [](auto& audio, NamEngine& model, auto&) { model.process(audio); };
  for (int tier : {0, 1}) {
    for (float position : {0.5f, 0.0f, 0.0625f, 0.25f, 0.75f, 0.9375f, 1.0f}) {
      auto reference = build(std::exp2(2 * position - 1));
      auto low = build(0.5f), high = build(2.0f);
      for (auto* engine : {reference.get(), low.get(), high.get(), anchor.get()})
        engine->setSlimmableSize(tier);
      amp.setSlimmableSize(tier);
      anchor->prepare(127);
      amp.prepare(127, kFs);
      settings.position[0] = position;
      if (tier != 0 || position != 0.5f)  // First render uses the saved position directly.
        amp.setPosition(settings, true);
      juce::AudioBuffer<float> actual(1, 12000);
      const auto noise = makeNoise(12000, 725, 0.25f);
      actual.copyFrom(0, 0, noise.data(), actual.getNumSamples());
      auto expected = actual, a = actual, b = actual;
      low->process(a);
      high->process(b);
      reference->process(expected);
      ASSERT_TRUE(amp.process(actual, *anchor, level, render));
      double blend = 0, match = 0, energy = 0;
      for (int i = 0; i < actual.getNumSamples(); ++i) {
        const double target = expected.getSample(0, i);
        const double mixed = (1 - position) * a.getSample(0, i) + position * b.getSample(0, i);
        blend += std::pow(mixed - target, 2);
        match += std::pow(actual.getSample(0, i) - target, 2);
        energy += target * target;
      }
      ASSERT_GT(energy, 0);
      std::printf("A2 tier %d at %.4f relative RMS error: blend %.7g, match %.7g\n",
                  tier, position, std::sqrt(blend / energy), std::sqrt(match / energy));
      if (position == 0 || position == 1) EXPECT_EQ(match, 0);
      else if (position < 0.125f || position > 0.875f)
        EXPECT_LT(match, blend);  // One model is fading back to unity drive.
      else {
        EXPECT_LT(match, blend * 0.5);
        EXPECT_LT(match / energy, 1.0e-6);
      }
    }
  }

  // A true 13-step gap must not be reported as a successful 12-step fit.
  auto beyond = build(0.5f);
  DynamicAmp::Engines distant;
  distant[0] = build(std::exp2(7.0f / 6));
  DynamicAmp clipped(std::move(distant), settings);
  ASSERT_TRUE(clipped.validateAndPrepare(*beyond, 127).isEmpty());
  EXPECT_FALSE(clipped.matchesDrive());

  // The actual preset loader must retain the option and publish the match.
  auto block = fixture(1.0);
  for (auto cached : block.getChildWithName("ModelCache")) {
    const auto bytes = scaled(static_cast<int>(cached["modelId"]) == 100 ? 0.5f : 2.0f).dump();
    cached.setProperty("data", juce::MemoryBlock(bytes.data(), bytes.size()), nullptr);
  }
  settings.position[0] = 0.5f;
  settings.write(block);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.setPlayConfigDetails(2, 2, kFs, 127);
  proc.prepareToPlay(kFs, 127);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(loaded(proc));
  const auto restored = bank(proc);
  ASSERT_TRUE(static_cast<bool>(restored["driveMatched"])) << restored["error"].toString();
  EXPECT_DOUBLE_EQ(static_cast<double>(restored["axes"][0]["value"]), 0.5);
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
  ASSERT_TRUE(proc.setDynamicAmp("amp", models, ""));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  juce::MidiBuffer midi;
  for (int v : {100, 38})
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 14, v), 0);
  juce::AudioBuffer<float> buffer(2, 512);
  buffer.clear();
  proc.processBlock(buffer, midi);
  ASSERT_TRUE(loaded(proc));
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 38.0f / 127.0f, 1.0e-6f);
}

TEST_F(DynamicAmpTest, StaleFailureCannotStartBypassFadeOrDisturbBankSwap) {
  // Isolate both orderings of the fade handshake without a timing race.
  ChainBlock block("amp", ChainBlockType::NAM);
  block.setModelRequest(1);
  ASSERT_TRUE(block.beginSwapFade(1, false));
  block.setModelRequest(2, true);
  EXPECT_FALSE(block.swapFadePending.load());
  EXPECT_FALSE(block.beginSwapFade(1, false));
  EXPECT_FALSE(block.swapFadePending.load());
  ASSERT_TRUE(block.beginSwapFade(2, true));
  block.swapFadeDone.store(true);
  EXPECT_FALSE(block.beginSwapFade(1, false));
  EXPECT_TRUE(block.swapFadePending.load());
  EXPECT_TRUE(block.swapMuteWet.load());
  EXPECT_TRUE(block.swapFadeDone.load());

  ASSERT_NO_FATAL_FAILURE(load());
  const auto dead = juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile(juce::Uuid().toString() + ".nam");
  auto missing = models[0].clone();
  missing.getDynamicObject()->setProperty("id", 999);
  missing.getDynamicObject()->setProperty("model_url", juce::URL(dead).toString(false));
  ASSERT_TRUE(proc.switchModel("amp", 999, missing));
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["enabled"]));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.75));
}

TEST_F(DynamicAmpTest, StagedLocalBankHealsEveryFileBeforeRemoveAndUndo) {
  ImportedBank imported(true);
  proc.setPresetStoreForTesting(imported.temp);
  juce::ValueTree preset(PresetManager::kPresetTag);
  preset.setProperty("schemaVersion", 1, nullptr);
  preset.appendChild(imported.snapshot, nullptr);
  preset.appendChild(juce::ValueTree("Params"), nullptr);
  const auto saved = proc.presetStoreForTransfer().save("Imported", preset);
  ASSERT_TRUE(saved.id.isNotEmpty());
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  auto* messages = juce::MessageManager::getInstance();
  processStereo(proc, makeNoise(512, 32, 0.01f));
  ASSERT_TRUE(proc.loadPreset(saved.id));
  // With callbacks active this must stage, then splice on the message thread.
  ASSERT_NE(proc.getChainState(-1)["preset"]["id"].toString(), saved.id);
  for (int i = 0; i < 1000 && proc.getChainState(-1)["preset"]["id"].toString() != saved.id; ++i)
    messages->runDispatchLoopUntil(10);
  ASSERT_EQ(proc.getChainState(-1)["preset"]["id"].toString(), saved.id);
  ASSERT_TRUE(loaded(proc));
  for (const auto& file : imported.files)
    ASSERT_TRUE(file.existsAsFile());
  ASSERT_TRUE(proc.removeChainBlock("amp"));
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["enabled"]));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 0.625f, 1.0e-6f);
}

TEST_F(DynamicAmpTest, CancelAuditionReturnsToTheAnchorWhenAnotherCaptureIsMissing) {
  ImportedBank imported(false);
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(imported.snapshot);
  ASSERT_TRUE(loaded(proc));
  ASSERT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));

  // Audition a valid capture with the same metadata and a quarter of
  // the anchor's output so a stale engine fails the level comparison.
  ASSERT_TRUE(imported.temp.createDirectory().wasOk());
  const auto auditionFile = imported.temp.getChildFile("preview.nam");
  const auto bytes = fixture(0.25).getChildWithName("ModelCache").getChild(1).getProperty("data");
  const auto* raw = bytes.getBinaryData();
  ASSERT_NE(raw, nullptr);
  ASSERT_TRUE(auditionFile.replaceWithData(raw->getData(), raw->getSize()));
  const auto tone = juce::JSON::parse(R"({"id":8,"title":"Preview","format":"nam",
                                            "models":[{"id":200,"name":"Preview"}]})");
  tone["models"][0].getDynamicObject()->setProperty("model_url", juce::URL(auditionFile).toString(false));

  const double original = settledLevel();
  ASSERT_GT(original, 1.0e-5);
  letAudioGoIdle();
  ASSERT_TRUE(proc.beginAudition(juce::JSON::toString(tone), "amp"));
  ASSERT_TRUE(loaded(proc));
  ASSERT_NEAR(settledLevel() / original, 0.25, 0.01);
  letAudioGoIdle();
  ASSERT_TRUE(proc.cancelAudition());
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 0.625f, 1.0e-6f);
  EXPECT_NEAR(settledLevel() / original, 1.0, 0.01);

  ASSERT_TRUE(proc.retryModelLoad("amp"));
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_NEAR(settledLevel() / original, 1.0, 0.01);
}

TEST_F(DynamicAmpTest, FailedRestoreKeepsTheBankAndPositionThroughSaveAndRetry) {
  ImportedBank imported(false);
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(imported.snapshot);
  ASSERT_TRUE(loaded(proc));
  const auto missing = bank(proc);
  ASSERT_TRUE(static_cast<bool>(missing["enabled"]));
  EXPECT_TRUE(static_cast<bool>(missing["unavailable"]));
  EXPECT_TRUE(missing["error"].toString().isNotEmpty());
  juce::MemoryBlock data;
  proc.getStateInformation(data);
  const auto state = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                   data.getSize() - 4);
  const auto block = state.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(block.getChildWithName("ModelCache").getNumChildren(), 1);
  const auto parked = block.getChildWithName("DynamicAmp");
  ASSERT_TRUE(parked.isValid());
  EXPECT_EQ(juce::JSON::parse(parked["models"].toString()).size(), 2);
  EXPECT_NEAR(static_cast<float>(parked["gain"]), 0.625f, 1.0e-6f);
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(imported.files[1]));
  ASSERT_TRUE(proc.retryModelLoad("amp"));
  ASSERT_TRUE(loaded(proc));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_TRUE(bank(proc)["error"].toString().isEmpty());
  EXPECT_NEAR(static_cast<float>(bank(proc)["axes"][0]["value"]), 0.625f, 1.0e-6f);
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
