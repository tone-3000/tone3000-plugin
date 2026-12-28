#include "chain_test_helpers.h"
#include "AppData.h"
#include "NAM/slimmable.h"
#include "json.hpp"
#include <initializer_list>
#include <limits>

namespace {

// The actual A2 fixture with another output scale in each tier.
std::string scaledCapture(double scale) {
  auto model = nlohmann::json::parse(testFile("a2-amp-test.nam").loadFileAsString().toStdString());
  for (auto& tier : model["config"]["submodels"]) {
    auto& output = tier["model"]["weights"].back();
    output = output.get<double>() * scale;
    tier["model"]["config"]["head_scale"] = output;
  }
  return model.dump();
}

void cacheCapture(juce::ValueTree& block, int id, const std::string& bytes) {
  juce::ValueTree cached("CachedModel");
  cached.setProperty("modelId", id, nullptr);
  cached.setProperty("data", juce::MemoryBlock(bytes.data(), bytes.size()), nullptr);
  block.getChildWithName("ModelCache").appendChild(cached, nullptr);
}

// Both captures are the actual A2 fixture. Alter only the output scale of
// the second, so the exact polarity-corrected mix is known.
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
  cacheCapture(block, 101, scaledCapture(scale));
  return block;
}

// Three channels with a different output level for every capture. Lead is
// recorded with reversed polarity. Crunch has a single capture and no dials.
juce::ValueTree channelFixture() {
  auto block = fixture(0.5);
  auto tone = juce::JSON::parse(block["toneJson"].toString());
  auto models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Clean Gain 2","dynamicChannel":"Clean"},
    {"id":101,"name":"Atlas Clean Gain 8","dynamicChannel":"clean"},
    {"id":102,"name":"Atlas Lead Gain 3","dynamicChannel":"Lead"},
    {"id":103,"name":"Atlas Lead Gain 7","dynamicChannel":"Lead"},
    {"id":104,"name":"Atlas Crunch","dynamicChannel":"Crunch"}
  ])");
  const auto url = juce::URL(testFile("a2-amp-test.nam")).toString(false);
  for (auto& m : *models.getArray())
    m.getDynamicObject()->setProperty("model_url", url);
  tone.getDynamicObject()->setProperty("models", models);
  block.setProperty("toneJson", juce::JSON::toString(tone), nullptr);
  cacheCapture(block, 102, scaledCapture(-0.25));
  cacheCapture(block, 103, scaledCapture(-0.125));
  cacheCapture(block, 104, scaledCapture(0.4));
  return block;
}

void restoreBlock(ChainTestProcessor& proc, const juce::ValueTree& block) {
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(snapshot);
}

std::unique_ptr<NamEngine> captureEngine(const std::string& json) {
  std::vector<std::unique_ptr<nam::DSP>> instances;
  instances.push_back(nam::get_dsp(nlohmann::json::parse(json)));
  auto engine = std::make_unique<NamEngine>(std::move(instances), 1);
  engine->prepare(127);
  return engine;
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
    settings.position()[0] = 0.625f;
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

struct TempFolder {
  juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-amp-test-" + juce::Uuid().toString());
  ~TempFolder() { dir.deleteRecursively(); }
};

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
    restoreBlock(proc, block);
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

  void loadChannels(ChainTestProcessor& target) {
    const auto block = channelFixture();
    models = juce::JSON::parse(block["toneJson"].toString())["models"];
    restoreBlock(target, block);
    ASSERT_TRUE(waitForChainLoaded(target));
    ASSERT_TRUE(target.setDynamicAmp("amp", models, ""));
    ASSERT_TRUE(loaded(target));
    const auto state = bank(target);
    ASSERT_TRUE(static_cast<bool>(state["enabled"])) << state["error"].toString();
    ASSERT_EQ(state["channels"].size(), 3);
  }

  static void expectDial(TONE3000Processor& target, int channel, double value) {
    const auto state = bank(target);
    EXPECT_EQ(static_cast<int>(state["channel"]), channel);
    ASSERT_EQ(state["axes"].size(), 1);
    EXPECT_NEAR(static_cast<double>(state["axes"][0]["value"]), value, 1e-6);
  }
};

TEST_F(DynamicAmpTest, DifferentRealAmpsPlayAsChannelsAndMixOnlyWhileSwitching) {
  // Two recordings of unrelated amps, 17 samples apart. They must never blend
  // on a dial, but they are valid channels. Run a separate engine for each
  // capture. The bank only equals their mix if none of its engines ever pauses.
  const auto other = testFile("a2-am-test-2.nam").loadFileAsString().toStdString();
  models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Clean Gain 2","dynamicChannel":"Clean"},
    {"id":101,"name":"Atlas Clean Gain 8","model_url":"file:///b.nam","dynamicChannel":"Clean"},
    {"id":102,"name":"Atlas Lead","model_url":"file:///c.nam","dynamicChannel":"Lead"}
  ])");
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr) << error;
  settings.position()[0] = 0.5f;
  auto anchor = captureEngine(scaledCapture(1));
  DynamicAmp::Engines extras;
  extras[1] = captureEngine(scaledCapture(0.5));
  extras[2] = captureEngine(other);
  const auto* leadEngine = extras[2].get();
  DynamicAmp amp(std::move(extras), settings);
  ASSERT_EQ(amp.validateAndPrepare(*anchor, 127), juce::String());
  EXPECT_LT(amp.blendCheck().setting, 0);

  auto clean = captureEngine(scaledCapture(1)), quiet = captureEngine(scaledCapture(0.5)),
       lead = captureEngine(other);
  juce::LinearSmoothedValue<float> level;
  const auto render = [](auto& audio, NamEngine& model, auto&) { model.process(audio); };
  const auto noise = makeNoise(24 * 512, 725, 0.25f);
  double weight = 0, from = 0, target = 0, peak = 0, worst = 0, leak = 0;
  int step = 1440;
  const auto select = [&](int channel) {
    settings.channel = channel;
    amp.setPosition(settings);
    from = weight;
    target = channel;
    step = 0;
  };
  for (int block = 0; block < 24; ++block) {
    // Reverse the first switch after 512 of its 1440 samples.
    if (block == 8) select(1);
    if (block == 9) select(0);
    if (block == 16) select(1);
    juce::AudioBuffer<float> actual(1, 512);
    actual.copyFrom(0, 0, noise.data() + block * 512, 512);
    auto a = actual, b = actual, c = actual;
    clean->process(a);
    quiet->process(b);
    lead->process(c);
    ASSERT_TRUE(amp.process(actual, *anchor, level, render));
    for (int n = 0; n < 512; ++n) {
      weight = from + (target - from) * std::min(1.0, ++step / 1440.0);
      const double dial = 0.5 * a.getSample(0, n) + 0.5 * b.getSample(0, n);
      const double expected = (1 - weight) * dial + weight * c.getSample(0, n);
      peak = std::max(peak, std::abs(expected));
      worst = std::max(worst, std::abs(actual.getSample(0, n) - expected));
      if (weight == 1)
        leak = std::max(leak, std::abs(static_cast<double>(actual.getSample(0, n)) - c.getSample(0, n)));
    }
  }
  ASSERT_EQ(weight, 1);
  ASSERT_GT(peak, 1e-3);
  EXPECT_LT(worst / peak, 2e-4);
  EXPECT_EQ(leak, 0);

  // Keep moving the incoming dial every callback. Isolate the outgoing
  // channel by rendering a constant one for Lead and zero for Clean.
  settings.channel = 0;
  for (int block = 0; block < 24; ++block) {
    settings.position()[0] = block / 24.0f;
    amp.setPosition(settings);
    juce::AudioBuffer<float> audio(1, 64);
    audio.clear();
    ASSERT_TRUE(amp.process(audio, *anchor, level, [&](auto& slice, auto& engine, auto&) {
      std::fill_n(slice.getWritePointer(0), slice.getNumSamples(), &engine == leadEngine ? 1.f : 0.f);
    }));
    const auto remaining = std::max(0.f, 1.f - (block + 1) * 64 / 1440.f);
    EXPECT_NEAR(audio.getSample(0, 63), remaining, 3e-5f);
  }

  // The same recording is no substitute for a setting of the first amp.
  models[2].getDynamicObject()->setProperty("name", "Atlas Clean Gain 5");
  for (auto& model : *models.getArray())
    model.getDynamicObject()->removeProperty("dynamicChannel");
  settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr) << error;
  DynamicAmp::Engines mixed;
  mixed[1] = captureEngine(scaledCapture(0.5));
  mixed[2] = captureEngine(other);
  DynamicAmp blended(std::move(mixed), settings);
  EXPECT_TRUE(blended.validateAndPrepare(*anchor, 127).isNotEmpty());
}

TEST_F(DynamicAmpTest, ChannelsAlignPolarityAndStillRejectUnsafeBlends) {
  struct Path : nam::DSP {
    Path(double g, size_t d) : nam::DSP(1, 1, kFs), gain(g), delay(d) {}
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int frames) override {
      for (int n = 0; n < frames; ++n, ++at) {
        history[at % history.size()] = in[0][n];
        out[0][n] = gain * history[(at + history.size() - delay) % history.size()];
      }
    }
    double gain;
    size_t delay, at = 0;
    std::array<double, 64> history{};
  };
  const auto engine = [](double gain, size_t delay = 0) {
    std::vector<std::unique_ptr<nam::DSP>> instances;
    instances.push_back(std::make_unique<Path>(gain, delay));
    auto result = std::make_unique<NamEngine>(std::move(instances), 1);
    result->prepare(127);
    return result;
  };
  models = juce::JSON::parse(R"([
    {"id":101,"name":"Atlas Lead Gain 2","model_url":"file:///b.nam","dynamicChannel":"Lead"},
    {"id":102,"name":"Atlas Lead Gain 8","model_url":"file:///c.nam","dynamicChannel":"Lead"},
    {"id":100,"name":"Atlas Clean","dynamicChannel":"Clean"}
  ])");
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr) << error;
  EXPECT_EQ(settings.channel, 1);
  auto anchor = engine(1);
  const auto check = [&](std::unique_ptr<NamEngine> low, std::unique_ptr<NamEngine> high) {
    DynamicAmp::Engines extras;
    extras[0] = std::move(low);
    extras[1] = std::move(high);
    return DynamicAmp(std::move(extras), settings).validateAndPrepare(*anchor, 127).isEmpty();
  };
  EXPECT_TRUE(check(engine(1, 5), engine(1, 5)));    // a channel as a whole may arrive later
  EXPECT_FALSE(check(engine(1), engine(1, 5)));      // two settings on one dial may not
  EXPECT_FALSE(check(engine(0), engine(0)));

  DynamicAmp::Engines extras;
  extras[0] = engine(-2);
  extras[1] = engine(3);  // reversed against its own channel, not the anchor
  DynamicAmp amp(std::move(extras), settings);
  ASSERT_EQ(amp.validateAndPrepare(*anchor, 127), juce::String());
  juce::LinearSmoothedValue<float> level;
  const auto render = [](auto& audio, NamEngine& model, auto&) { model.process(audio); };
  settings.channel = 0;
  for (float position : {0.0f, 1.0f}) {
    settings.position()[0] = position;
    amp.setPosition(settings, true);
    juce::AudioBuffer<float> audio(1, 16);
    std::fill_n(audio.getWritePointer(0), 16, 0.1f);
    ASSERT_TRUE(amp.process(audio, *anchor, level, render));
    EXPECT_FLOAT_EQ(audio.getSample(0, 15), position == 0 ? 0.2f : 0.3f);
  }
}

TEST_F(DynamicAmpTest, EachChannelPlaysAloneAndKeepsItsOwnDials) {
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  auto state = bank(proc);
  EXPECT_EQ(state["channels"][0].toString(), "Clean");
  EXPECT_EQ(state["channels"][1].toString(), "Lead");
  EXPECT_EQ(state["channels"][2].toString(), "Crunch");
  EXPECT_EQ(state["models"].size(), 5);
  EXPECT_EQ(state["axes"][0]["stops"].size(), 2);
  EXPECT_NEAR(static_cast<double>(state["axes"][0]["min"]), 0.2, 1e-6);
  expectDial(proc, 0, 0);
  const double reference = settledLevel();
  ASSERT_GT(reference, 1.0e-5);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_NEAR(settledLevel() / reference, 0.75, 0.005);

  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  state = bank(proc);
  EXPECT_NEAR(static_cast<double>(state["axes"][0]["min"]), 0.3, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["axes"][0]["max"]), 0.7, 1e-6);
  expectDial(proc, 1, 0);
  EXPECT_NEAR(settledLevel() / reference, 0.25, 0.005);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 1));
  EXPECT_NEAR(settledLevel() / reference, 0.125, 0.005);

  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 2));
  EXPECT_EQ(bank(proc)["axes"].size(), 0);
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_NEAR(settledLevel() / reference, 0.4, 0.005);

  EXPECT_FALSE(proc.setDynamicAmpChannel("amp", 3));
  EXPECT_FALSE(proc.setDynamicAmpChannel("amp", -1));
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 0));
  expectDial(proc, 0, 0.5);
  EXPECT_NEAR(settledLevel() / reference, 0.75, 0.005);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  expectDial(proc, 1, 1);
  EXPECT_NEAR(settledLevel() / reference, 0.125, 0.005);
}

TEST_F(DynamicAmpTest, SwitchingChannelsLeavesNoGapInTheRunningChain) {
  // An identical rig that stays on Clean provides the signal to compare. The
  // gain between the two must glide from 1 to the 0.25 of the Lead capture.
  ChainTestProcessor steady;
  ASSERT_NO_FATAL_FAILURE(loadChannels(steady));
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  const auto lead = makeNoise(65536, 149, 0.03f);
  processStereo(steady, lead);
  processStereo(proc, lead);
  const auto run = [&](int frames, unsigned seed) {
    constexpr int window = 256;
    const auto in = makeNoise(frames, seed, 0.03f);
    const auto a = processStereo(steady, in).first, b = processStereo(proc, in).first;
    std::vector<double> gains;
    for (int start = 0; start < frames; start += window) {
      double meanA = 0, meanB = 0, aa = 0, ab = 0, bb = 0;
      for (int n = start; n < start + window; ++n) {
        meanA += a[n] / window;
        meanB += b[n] / window;
      }
      for (int n = start; n < start + window; ++n) {
        aa += (a[n] - meanA) * (a[n] - meanA);
        ab += (a[n] - meanA) * (b[n] - meanB);
        bb += (b[n] - meanB) * (b[n] - meanB);
      }
      EXPECT_GT(aa, 0);
      EXPECT_GT(ab / std::sqrt(aa * bb), 0.98);
      gains.push_back(ab / aa);
    }
    return gains;
  };
  for (const double gain : run(1024, 5))
    EXPECT_NEAR(gain, 1, 1e-3);

  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  auto gains = run(4096, 6);
  EXPECT_GT(gains[0], 0.85);
  EXPECT_GT(gains[2], 0.35);
  for (size_t i = 1; i < gains.size(); ++i)
    EXPECT_LT(gains[i], gains[i - 1] + 0.02);
  for (const double gain : gains)
    EXPECT_GT(gain, 0.24);
  EXPECT_NEAR(gains.back(), 0.25, 0.005);

  // Switch back, then change direction before the ramp has finished.
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 0));
  const auto rising = run(512, 7);
  EXPECT_GT(rising.back(), rising.front());
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  gains = run(4096, 8);
  EXPECT_NEAR(gains.front(), rising.back(), 0.15);
  for (size_t i = 1; i < gains.size(); ++i)
    EXPECT_LT(gains[i], gains[i - 1] + 0.02);
  EXPECT_NEAR(gains.back(), 0.25, 0.005);
}

TEST_F(DynamicAmpTest, UndoPresetAndProjectRestoreTheChannelAndEveryDial) {
  TempFolder temp;
  proc.setPresetStoreForTesting(temp.dir);
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.625));
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.25));

  ASSERT_TRUE(proc.undoChain());
  // The bank stays loaded. Only the position moves.
  EXPECT_FALSE(static_cast<bool>(bank(proc)["loading"]));
  expectDial(proc, 1, 0);
  ASSERT_TRUE(proc.undoChain());
  expectDial(proc, 0, 0.625);
  ASSERT_TRUE(proc.redoChain());
  expectDial(proc, 1, 0);
  ASSERT_TRUE(proc.redoChain());
  expectDial(proc, 1, 0.25);
  EXPECT_FALSE(static_cast<bool>(bank(proc)["loading"]));

  juce::MemoryBlock data;
  proc.getStateInformation(data);
  ChainTestProcessor copy;
  copy.setPlayConfigDetails(2, 2, kFs, 512);
  copy.prepareToPlay(kFs, 512);
  copy.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
  ASSERT_TRUE(loaded(copy));
  EXPECT_FALSE(static_cast<bool>(bank(copy)["unavailable"])) << bank(copy)["error"].toString();
  EXPECT_EQ(bank(copy)["manualAxis"].toString(), "");
  expectDial(copy, 1, 0.25);
  ASSERT_TRUE(copy.setDynamicAmpChannel("amp", 0));
  expectDial(copy, 0, 0.625);

  // A version without channels knows an empty name, "custom" and the seven
  // axis ids. Any other name makes it play the original capture alone.
  const auto state = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                   data.getSize() - 4);
  const auto saved = state.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks")
                         .getChild(0).getChildWithName("DynamicAmp")["manualAxis"].toString();
  EXPECT_NE(saved, "");
  EXPECT_NE(saved, "custom");
  for (const auto* id : capturegrid::ids)
    EXPECT_NE(saved, id);

  const auto preset = proc.savePreset("Channels");
  ASSERT_TRUE(preset.isObject());
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 1));
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 2));
  ASSERT_TRUE(proc.loadPreset(preset["id"].toString()));
  ASSERT_TRUE(loaded(proc));
  expectDial(proc, 1, 0.25);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 0));
  expectDial(proc, 0, 0.625);
}

TEST_F(DynamicAmpTest, EditingABankKeepsTheChannelAndItsDials) {
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.625));
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.25));
  // Lead moves from index 1 to 0.
  const juce::Array<juce::var> reordered{models[2], models[3], models[0], models[1]};
  ASSERT_TRUE(proc.setDynamicAmp("amp", reordered, ""));
  ASSERT_TRUE(loaded(proc));
  ASSERT_EQ(bank(proc)["channels"].size(), 2);
  expectDial(proc, 0, 0.25);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  expectDial(proc, 1, 0.625);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 0));

  auto renamed = juce::var(reordered).clone();
  for (int i : {0, 1})
    renamed[i].getDynamicObject()->setProperty("dynamicChannel", "Solo");
  auto extended = renamed.clone();
  extended.append(models[4].clone());
  extended[4].getDynamicObject()->setProperty("name", "Atlas Lead Gain 5");
  extended[4].getDynamicObject()->setProperty("dynamicChannel", "Solo");
  ASSERT_TRUE(proc.setDynamicAmp("amp", extended, ""));
  ASSERT_TRUE(loaded(proc));
  ASSERT_EQ(bank(proc)["models"].size(), 5);
  expectDial(proc, 0, 0.25);
  ASSERT_TRUE(proc.setDynamicAmp("amp", renamed, ""));
  ASSERT_TRUE(loaded(proc));
  EXPECT_EQ(bank(proc)["channels"][0].toString(), "Solo");
  expectDial(proc, 0, 0.25);
  // Keep the renamed pair selected even if a different capture takes
  // its old name. The new group must not inherit the pair's state.
  auto reused = renamed.clone();
  reused[0].getDynamicObject()->setProperty("dynamicChannel", "Lead");
  reused[1].getDynamicObject()->setProperty("dynamicChannel", "Lead");
  reused.append(models[4].clone());
  reused[4].getDynamicObject()->setProperty("dynamicChannel", "Solo");
  ASSERT_TRUE(proc.setDynamicAmp("amp", reused, ""));
  ASSERT_TRUE(loaded(proc));
  expectDial(proc, 0, 0.25);
  ASSERT_TRUE(proc.setDynamicAmp("amp", renamed, ""));
  ASSERT_TRUE(loaded(proc));
  for (int i = 0; i < 4; ++i)
    renamed[i].getDynamicObject()->setProperty("dynamicChannel", i < 2 ? "Clean" : "Solo");
  ASSERT_TRUE(proc.setDynamicAmp("amp", renamed, ""));
  ASSERT_TRUE(loaded(proc));
  expectDial(proc, 0, 0.25);

  // Without channels the anchor's own dial position remains.
  juce::Array<juce::var> plain{models[0].clone(), models[1].clone()};
  for (auto& model : plain)
    model.getDynamicObject()->removeProperty("dynamicChannel");
  ASSERT_TRUE(proc.setDynamicAmp("amp", plain, ""));
  ASSERT_TRUE(loaded(proc));
  EXPECT_EQ(bank(proc)["channels"].size(), 0);
  expectDial(proc, 0, 0.625);
}

TEST_F(DynamicAmpTest, MidiMovesOnlyTheSelectedChannel) {
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("dynamicGain", 14));
  const auto send = [&](int value) {
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 14, value), 0);
    juce::AudioBuffer<float> buffer(2, 512);
    buffer.clear();
    proc.processBlock(buffer, midi);
  };
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  send(38);
  expectDial(proc, 1, 38.0 / 127);
  // Crunch has no Gain dial. The pedal must not reach the hidden channels.
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 2));
  send(100);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 1));
  expectDial(proc, 1, 38.0 / 127);
  ASSERT_TRUE(proc.setDynamicAmpChannel("amp", 0));
  expectDial(proc, 0, 0);
}

TEST_F(DynamicAmpTest, MidiSwitchesChannelsBeforeMovingTheirDials) {
  ASSERT_NO_FATAL_FAILURE(loadChannels(proc));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("dynamicChannel", 15));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("dynamicGain", 14));
  const auto send = [&](std::initializer_list<juce::MidiMessage> events) {
    juce::MidiBuffer midi;
    for (const auto& event : events)
      midi.addEvent(event, 0);
    juce::AudioBuffer<float> buffer(2, 512);
    buffer.clear();
    proc.processBlock(buffer, midi);
    return static_cast<int>(bank(proc)["channel"]);
  };
  const auto cc = [](int number, int value) { return juce::MidiMessage::controllerEvent(1, number, value); };
  // Three equal bands across the whole CC range.
  constexpr std::pair<int, int> bands[] = {{127, 2}, {85, 1}, {86, 2}, {42, 0}, {43, 1}, {0, 0}};
  for (const auto& [value, channel] : bands)
    EXPECT_EQ(send({cc(15, value)}), channel) << value;

  // Undo returns to the last edit, however many moves MIDI made after it.
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  EXPECT_EQ(send({cc(14, 38), cc(15, 64)}), 1);
  // The old Clean knob can send one more drag before the editor catches up.
  EXPECT_FALSE(proc.setDynamicAmpAxis("amp", "gain", 0.9, 0));
  expectDial(proc, 1, 38.0 / 127);
  EXPECT_EQ(send({cc(15, 0)}), 0);
  expectDial(proc, 0, 0.5);
  EXPECT_EQ(send({cc(15, 64)}), 1);
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.8, 1));
  letAudioGoIdle();
  // Edits to the same knob on two channels are separate gestures.
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  expectDial(proc, 1, 38.0 / 127);
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  expectDial(proc, 0, 0);

  auto* messages = juce::MessageManager::getInstance();
  const auto note = juce::MidiMessage::noteOn(1, 40, static_cast<juce::uint8>(100));
  proc.midiMapper.startLearn("dynamicChannel");
  messages->runDispatchLoopUntil(20);
  EXPECT_EQ(send({note}), 0);  // captured by Learn
  messages->runDispatchLoopUntil(20);
  EXPECT_EQ(send({note}), 1);
  EXPECT_EQ(send({note, note}), 0);
  EXPECT_EQ(send({note, note, note, note, note}), 2);
}

TEST_F(DynamicAmpTest, MidiChannelTargetSkipsAnOrdinaryBank) {
  ASSERT_NO_FATAL_FAILURE(load());
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.5));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("dynamicChannel", 15));
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 15, 127), 0);
  juce::AudioBuffer<float> buffer(2, 512);
  buffer.clear();
  proc.processBlock(buffer, midi);
  expectDial(proc, 0, 0.5);
}

TEST_F(DynamicAmpTest, RejectsMalformedChannelsAndKnobNames) {
  auto block = channelFixture();
  const auto original = juce::JSON::parse(block["toneJson"].toString())["models"];
  const auto accepts = [&](int row, const char* key, const juce::var& value, const char* axis = "") {
    const auto changed = original.clone();
    if (value.isUndefined())
      changed[row].getDynamicObject()->removeProperty(key);
    else
      changed[row].getDynamicObject()->setProperty(key, value);
    juce::String error;
    const bool valid = DynamicAmpSettings::make(changed, axis, 100, error).layout != nullptr;
    EXPECT_EQ(valid, error.isEmpty());
    return valid;
  };
  const auto accented = [](int length) {
    return juce::String::repeatedString(juce::String::fromUTF8("\xc3\xa9"), length);
  };
  EXPECT_TRUE(accepts(4, "dynamicChannel", " Crunch "));
  EXPECT_TRUE(accepts(4, "dynamicChannel", accented(16)));
  EXPECT_FALSE(accepts(4, "dynamicChannel", accented(17)));
  EXPECT_FALSE(accepts(4, "dynamicChannel", juce::var::undefined()));
  EXPECT_FALSE(accepts(4, "dynamicChannel", "  "));
  EXPECT_FALSE(accepts(4, "dynamicChannel", 3));
  EXPECT_FALSE(accepts(4, "dynamicChannel", "Crunch", "gain"));

  EXPECT_TRUE(accepts(0, "dynamicLabels", juce::JSON::parse(R"({"gain":"Sustain","master":"Output"})")));
  for (const char* labels : {R"({"gain":"Bass"})", R"({"gain":" bass "})", R"({"gain":""})", R"({"gain":3})",
                             R"({"gain":"Thirteen long"})", R"({"other":"Sustain"})", R"(["Sustain"])"})
    EXPECT_FALSE(accepts(0, "dynamicLabels", juce::JSON::parse(labels))) << labels;

  auto single = original.clone();
  for (auto& model : *single.getArray())
    model.getDynamicObject()->setProperty("dynamicChannel", "Clean");
  juce::String error;
  EXPECT_EQ(DynamicAmpSettings::make(single, "", 100, error).layout, nullptr);

  // Neither half of the saved form may stand alone.
  DynamicAmpSettings::make(original, "", 100, error).write(block);
  auto node = block.getChildWithName("DynamicAmp");
  ASSERT_NE(DynamicAmpSettings::read(block, error).layout, nullptr) << error;
  node.setProperty("manualAxis", "", nullptr);
  EXPECT_EQ(DynamicAmpSettings::read(block, error).layout, nullptr);
  EXPECT_TRUE(error.isNotEmpty());
}

TEST_F(DynamicAmpTest, BanksWithoutChannelsKeepTheirSavedFormAndMeaning) {
  auto block = fixture(1.0);
  models = juce::JSON::parse(block["toneJson"].toString())["models"];
  juce::String error;
  auto settings = DynamicAmpSettings::make(models, "", 100, error);
  ASSERT_NE(settings.layout, nullptr) << error;
  settings.position()[0] = 0.625f;
  settings.write(block);
  auto node = block.getChildWithName("DynamicAmp");
  EXPECT_EQ(node.getNumProperties(), 3);
  EXPECT_EQ(node.getNumChildren(), 0);
  EXPECT_EQ(node["manualAxis"].toString(), "");
  EXPECT_EQ(node["models"].toString(), juce::JSON::toString(models, true));
  EXPECT_FLOAT_EQ(static_cast<float>(node["gain"]), 0.625f);
  EXPECT_EQ(settings.toVar(false, {})["channels"].size(), 0);

  // Older versions took "Fuzz 5" for a part of the amp's name, and showed
  // Gain for a manual map whatever the captures were called.
  const auto restore = [&](const char* low, const char* high, const char* axis) {
    models[0].getDynamicObject()->setProperty("name", low);
    models[1].getDynamicObject()->setProperty("name", high);
    node.setProperty("models", juce::JSON::toString(models, true), nullptr);
    node.setProperty("manualAxis", axis, nullptr);
    const auto state = DynamicAmpSettings::read(block, error).toVar(false, error);
    ASSERT_EQ(state["axes"].size(), 1) << error;
    EXPECT_EQ(state["axes"][0]["id"].toString(), "gain");
    EXPECT_EQ(state["axes"][0]["label"].toString(), "Gain");
    EXPECT_FLOAT_EQ(static_cast<float>(state["axes"][0]["value"]), 0.625f);
  };
  restore("Atlas Fuzz 5 Gain 2", "Atlas Fuzz 5 Gain 8", "");
  models[0].getDynamicObject()->setProperty("dynamicValues", juce::JSON::parse(R"({"gain":0.2})"));
  models[1].getDynamicObject()->setProperty("dynamicValues", juce::JSON::parse(R"({"gain":0.8})"));
  restore("Atlas Fuzz 2", "Atlas Fuzz 8", "custom");

  // A new bank stores the caption it was set up with.
  DynamicAmpSettings::make(models, "", 100, error).write(block);
  block.removeChild(node, nullptr);
  const auto state = DynamicAmpSettings::read(block, error).toVar(false, error);
  ASSERT_EQ(state["axes"].size(), 1) << error;
  EXPECT_EQ(state["axes"][0]["label"].toString(), "Fuzz");
}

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
  settings.position()[0] = 0.5f;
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
  settings.position()[0] = 1.0f;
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
  settings.position()[0] = 0.5f;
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
      settings.position()[0] = position;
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

  // The pair above is measurable, so only the caption can decide here.
  for (const char* control : {"Drive", "Fuzz"}) {
    const auto renamed = models.clone();
    renamed[0].getDynamicObject()->setProperty("name", "Atlas " + juce::String(control) + " 10");
    renamed[1].getDynamicObject()->setProperty("name", "Atlas " + juce::String(control) + " 0");
    const auto pedal = DynamicAmpSettings::make(renamed, "", 100, error);
    ASSERT_NE(pedal.layout, nullptr) << error;
    auto low = build(0.5f);
    DynamicAmp::Engines high;
    high[0] = build(2.0f);
    DynamicAmp captioned(std::move(high), pedal);
    ASSERT_TRUE(captioned.validateAndPrepare(*low, 127).isEmpty());
    EXPECT_EQ(captioned.matchesDrive(), control == std::string("Drive"));
  }

  // A sweep inside a channel keeps the plain blend, even when it would match.
  const auto split = juce::JSON::parse(R"([
    {"id":101,"name":"Atlas Clean Gain 10","model_url":"https://test.invalid/b.nam","dynamicDrive":true,
     "dynamicChannel":"Clean"},
    {"id":100,"name":"Atlas Clean Gain 0","dynamicChannel":"Clean"},
    {"id":102,"name":"Atlas Lead","model_url":"https://test.invalid/c.nam","dynamicChannel":"Lead"}
  ])");
  const auto channels = DynamicAmpSettings::make(split, "", 100, error);
  ASSERT_NE(channels.layout, nullptr) << error;
  auto low = build(0.5f);
  DynamicAmp::Engines rest;
  rest[0] = build(2.0f);
  rest[2] = build(1.0f);
  DynamicAmp channelled(std::move(rest), channels);
  ASSERT_TRUE(channelled.validateAndPrepare(*low, 127).isEmpty());
  EXPECT_FALSE(channelled.matchesDrive());

  // The actual preset loader must retain the option and publish the match.
  auto block = fixture(1.0);
  for (auto cached : block.getChildWithName("ModelCache")) {
    const auto bytes = scaled(static_cast<int>(cached["modelId"]) == 100 ? 0.5f : 2.0f).dump();
    cached.setProperty("data", juce::MemoryBlock(bytes.data(), bytes.size()), nullptr);
  }
  settings.position()[0] = 0.5f;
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

TEST_F(DynamicAmpTest, NormalizeOverrideRequiresCalibrationOnEveryCapture) {
  for (const bool both : {false, true}) {
    SCOPED_TRACE(both);
    auto block = fixture(0.5);
    auto cache = block.getChildWithName("ModelCache");
    for (int i = 0; i < (both ? 2 : 1); ++i) {
      auto model = nlohmann::json::parse(scaledCapture(i == 0 ? 1.0 : 0.5));
      model["metadata"]["output_level_dbu"] = 12.0;
      const auto bytes = model.dump();
      cache.getChild(i).setProperty("data", juce::MemoryBlock(bytes.data(), bytes.size()), nullptr);
    }
    ChainTestProcessor rig;
    juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
    lane.appendChild(block, nullptr);
    lane.appendChild(makeNamBlockTree("downstream", 8, 200), nullptr);
    snapshot.appendChild(lane, nullptr);
    rig.setPlayConfigDetails(2, 2, kFs, 512);
    rig.prepareToPlay(kFs, 512);
    rig.restoreFromTree(snapshot);
    ASSERT_TRUE(loaded(rig));
    ASSERT_TRUE(rig.getChainState(-1)["chain"][0].hasProperty("outputLevelDbu"));
    const auto captures = juce::JSON::parse(block["toneJson"].toString())["models"];
    ASSERT_TRUE(rig.setDynamicAmp("amp", captures, ""));
    ASSERT_TRUE(loaded(rig));
    ASSERT_TRUE(static_cast<bool>(bank(rig)["enabled"]));
    EXPECT_EQ(rig.getChainState(-1)["chain"][0].hasProperty("outputLevelDbu"), both);
    auto* calibration = rig.parameters.getParameter("calibrateInput");
    ASSERT_NE(calibration, nullptr);
    calibration->setValueNotifyingHost(1.0f);
    ASSERT_TRUE(rig.setDynamicAmpAxis("amp", "gain", 1.0));  // only the second capture
    const auto noise = makeNoise(65536, 149, 0.03f);
    const auto normalized = processStereo(rig, noise).first;
    ASSERT_TRUE(rig.setBlockParam("amp", "normalize", 0.0));
    const auto bypassed = processStereo(rig, noise).first;
    const float difference = settledMaxChannelDiff(normalized, bypassed);
    if (both)
      EXPECT_LT(difference, 1.0e-4f);
    else
      EXPECT_GT(difference, 1.0e-4f);
  }
}

TEST_F(DynamicAmpTest, FailedEnableKeepsOnlyCapturesThatPrepared) {
  ImportedBank files(false);  // also removes the stash copy healed on retry
  ASSERT_TRUE(files.local.createDirectory().wasOk());
  const auto& second = files.files[0];
  const auto& third = files.files[1];
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(second));
  ASSERT_TRUE(third.replaceWithText("{"));
  auto block = fixture(0.5);
  block.getChildWithName("ModelCache").removeChild(1, nullptr);
  restoreBlock(proc, block);
  ASSERT_TRUE(loaded(proc));
  models = juce::JSON::parse(R"([
    {"id":100,"name":"Atlas Gain 2"},
    {"id":101,"name":"Atlas Gain 5"},
    {"id":102,"name":"Atlas Gain 8"}
  ])");
  models[1].getDynamicObject()->setProperty("model_url", juce::URL(second).toString(false));
  models[2].getDynamicObject()->setProperty("model_url", juce::URL(third).toString(false));
  ASSERT_TRUE(proc.setDynamicAmp("amp", models, ""));
  ASSERT_TRUE(loaded(proc));
  ASSERT_FALSE(static_cast<bool>(bank(proc)["enabled"]));
  ASSERT_TRUE(bank(proc)["error"].toString().isNotEmpty());

  // Only the failed file is available on the second attempt.
  ASSERT_TRUE(second.deleteFile());
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(third));
  ASSERT_TRUE(proc.setDynamicAmp("amp", models, ""));
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["enabled"])) << bank(proc)["error"].toString();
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

TEST_F(DynamicAmpTest, RestoringBankSurvivesALargerResampledHostBlock) {
  ImportedBank imported(true);
  proc.setPlayConfigDetails(2, 2, kFs, 64);
  proc.prepareToPlay(kFs, 64);
  proc.restoreFromTree(imported.snapshot);
  // Change devices without waiting for the bank. At 44.1 kHz a full
  // callback needs more than 512 frames inside the 48 kHz chain.
  proc.setPlayConfigDetails(2, 2, 44100.0, 512);
  proc.prepareToPlay(44100.0, 512);
  ASSERT_TRUE(loaded(proc));
  ASSERT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
  ASSERT_TRUE(proc.setDynamicAmpAxis("amp", "gain", 0.75));
  processStereo(proc, makeNoise(16384, 32, 0.01f));
  EXPECT_TRUE(static_cast<bool>(proc.getChainState(-1)["chain"][0]["loaded"]));
}

TEST_F(DynamicAmpTest, CompletePresetStagesOverItsPlayingFallbackAnchor) {
  ImportedBank imported(true);
  proc.setPresetStoreForTesting(imported.temp);
  juce::ValueTree preset(PresetManager::kPresetTag);
  preset.setProperty("schemaVersion", 1, nullptr);
  preset.appendChild(imported.snapshot, nullptr);
  preset.appendChild(juce::ValueTree("Params"), nullptr);
  const auto saved = proc.presetStoreForTransfer().save("Complete", preset);
  ASSERT_TRUE(saved.id.isNotEmpty());
  auto incomplete = imported.snapshot.createCopy();
  incomplete.getChildWithName("ChainBlocks").getChild(0).getChildWithName("ModelCache")
      .removeChild(1, nullptr);
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(incomplete);
  ASSERT_TRUE(loaded(proc));
  ASSERT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));

  auto* messages = juce::MessageManager::getInstance();
  processStereo(proc, makeNoise(512, 32, 0.01f));
  ASSERT_TRUE(proc.loadPreset(saved.id));
  ASSERT_NE(proc.getChainState(-1)["preset"]["id"].toString(), saved.id);
  for (int i = 0; i < 1000 && proc.getChainState(-1)["preset"]["id"].toString() != saved.id; ++i)
    messages->runDispatchLoopUntil(10);
  ASSERT_EQ(proc.getChainState(-1)["preset"]["id"].toString(), saved.id);
  ASSERT_TRUE(loaded(proc));
  EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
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

TEST_F(DynamicAmpTest, RetryReplacesABrokenCaptureInsteadOfSavingIt) {
  ImportedBank imported(false);
  ASSERT_TRUE(imported.local.createDirectory().wasOk());
  ASSERT_TRUE(imported.files[1].replaceWithText("{"));
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(imported.snapshot);
  ASSERT_TRUE(loaded(proc));
  ASSERT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));

  juce::MemoryBlock data;
  proc.getStateInformation(data);
  const auto state = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                   data.getSize() - 4);
  const auto block = state.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(block.getChildWithName("ModelCache").getNumChildren(), 1);
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(imported.files[1]));
  ASSERT_TRUE(proc.retryModelLoad("amp"));
  ASSERT_TRUE(loaded(proc));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_TRUE(bank(proc)["error"].toString().isEmpty());
}

TEST_F(DynamicAmpTest, SettingsUndoKeepsTheFallbackAnchorUntilExplicitRetry) {
  ImportedBank imported(false);
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  proc.restoreFromTree(imported.snapshot);
  ASSERT_TRUE(loaded(proc));
  ASSERT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));
  const auto error = bank(proc)["error"].toString();

  // A fresh load would now succeed, changing the playing engine on Undo.
  ASSERT_TRUE(testFile("a2-amp-test.nam").copyFileTo(imported.files[1]));
  ASSERT_TRUE(proc.setBlockParam("amp", "mix", 0.25));
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(loaded(proc));
  EXPECT_TRUE(static_cast<bool>(bank(proc)["unavailable"]));
  EXPECT_EQ(bank(proc)["error"].toString(), error);
  ASSERT_TRUE(proc.retryModelLoad("amp"));
  ASSERT_TRUE(loaded(proc));
  EXPECT_FALSE(static_cast<bool>(bank(proc)["unavailable"]));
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
  TempFolder temp;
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
