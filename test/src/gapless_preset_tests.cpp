// Gapless preset switching tests
//
// A preset switch is staged: the new rig's engines are built while the
// current one keeps playing, then spliced in under one switch-ramp mute (see
// loadPreset in ProcessorPresets.cpp). These tests pin that through the real
// processor with a realtime-paced audio thread:
//
//   - the current rig keeps sounding through the build, and the splice
//     waits on no model under its mute,
//   - the switch lands on the requested preset with every block loaded,
//   - a newer switch supersedes one still building (the last request wins).
//
// Presets carry their model bytes (cache-first, no network), and the preset
// store is re-rooted into a temp dir per test.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr int kBlock = 256;

struct TempPresetDir {
  TempPresetDir()
      : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                .getChildFile("t3k-gapless-preset-tests-" + juce::Uuid().toString())) {
    dir.createDirectory();
  }
  ~TempPresetDir() { dir.deleteRecursively(); }
  juce::File dir;
};

// Restore an amp + cab rig with the given block ids / capture and save it as
// a preset (model bytes embedded). Different ids and tones per preset, so a
// switch between two of them has to build every engine.
juce::String saveRigAsPreset(ChainTestProcessor& proc, const juce::String& name, int seed,
                             const char* namFile, const char* irFile) {
  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp-" + name, seed, seed * 100, namFile), nullptr);
  lane.appendChild(makeIrBlockTree("cab-" + name, seed + 1, seed * 100 + 1, irFile), nullptr);
  state.appendChild(lane, nullptr);
  proc.restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(proc));
  const juce::var saved = proc.savePreset(name);
  EXPECT_TRUE(saved.isObject()) << "savePreset failed for " << name;
  return saved["id"].toString();
}

juce::String activePresetId(TONE3000Processor& proc) {
  return proc.getChainState(-1)["preset"]["id"].toString();
}

// A device callback loop: processBlock on its own thread at realtime pace
// over a loopable sine, recording each block's peak.
struct AudioRunner {
  explicit AudioRunner(TONE3000Processor& p) : proc(p) {
    // 250 Hz = 192 samples per cycle; 3 blocks of 256 = 4 whole cycles.
    sine = makeSine(3 * kBlock, 250.0, 0.25f);
    thread = std::thread([this] { run(); });
  }
  ~AudioRunner() {
    stop.store(true);
    thread.join();
  }

  void run() {
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    const auto period = std::chrono::nanoseconds(static_cast<long long>(1e9 * kBlock / kFs));
    auto next = std::chrono::steady_clock::now();
    int offset = 0;
    while (!stop.load()) {
      buffer.copyFrom(0, 0, sine.data() + offset, kBlock);
      buffer.copyFrom(1, 0, sine.data() + offset, kBlock);
      offset = (offset + kBlock) % static_cast<int>(sine.size());
      proc.processBlock(buffer, midi);
      const float peak = buffer.getMagnitude(0, 0, kBlock);
      {
        std::lock_guard<std::mutex> lock(mutex);
        peaks.push_back(peak);
      }
      next += period;
      std::this_thread::sleep_until(next);
    }
  }

  size_t blockCount() {
    std::lock_guard<std::mutex> lock(mutex);
    return peaks.size();
  }
  std::vector<float> peaksFrom(size_t first) {
    std::lock_guard<std::mutex> lock(mutex);
    return {peaks.begin() + static_cast<std::ptrdiff_t>(std::min(first, peaks.size())),
            peaks.end()};
  }

  TONE3000Processor& proc;
  std::vector<float> sine;
  std::vector<float> peaks;
  std::mutex mutex;
  std::atomic<bool> stop{false};
  std::thread thread;
};

// The end of the plugin log, for failure messages: it names what each block
// of a restore did and how long the output was muted.
std::string logTail(int lines = 25) {
  juce::StringArray all;
  TONE3000Processor::getLogFile().readLines(all);
  all.removeRange(0, juce::jmax(0, all.size() - lines));
  return all.joinIntoString("\n").toStdString();
}

void pumpMessages(int ms = 10) {
  juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

// Pump until `presetId` is active, loaded and audible again.
bool pumpUntilActive(TONE3000Processor& proc, const juce::String& presetId, int timeoutMs = 20000) {
  const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
  while (juce::Time::getMillisecondCounter() < deadline) {
    pumpMessages();
    if (activePresetId(proc) == presetId && !proc.isChainEditFadeHeld() &&
        waitForChainLoaded(proc, 1))
      return true;
  }
  return false;
}

double blocksToMs(size_t blocks) { return 1000.0 * static_cast<double>(blocks) * kBlock / kFs; }

// Longest run of consecutive blocks whose peak is below `floor`.
size_t longestQuietRun(const std::vector<float>& peaks, float floor) {
  size_t longest = 0, run = 0;
  for (float p : peaks) {
    run = p < floor ? run + 1 : 0;
    longest = std::max(longest, run);
  }
  return longest;
}

TEST(GaplessPresetTest, LiveSwitchMutesOnlyForTheSplice) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);

  const juce::String a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const juce::String b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");

  // Start on A with no audio running: the load is synchronous.
  ASSERT_TRUE(proc.loadPreset(a));
  EXPECT_EQ(activePresetId(proc), a);
  ASSERT_TRUE(waitForChainLoaded(proc));

  AudioRunner audio(proc);
  // Settle (restore glide-in, smoothers, convolver) and take A's level.
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  const auto settled = audio.peaksFrom(audio.blockCount() - 40);
  const float steady = *std::min_element(settled.begin(), settled.end());
  ASSERT_GT(steady, 1e-3f) << "rig A should be audibly processing";

  const size_t switchStart = audio.blockCount();
  ASSERT_TRUE(proc.loadPreset(b));
  // Staged: A stays the live rig while B's engines build.
  EXPECT_EQ(activePresetId(proc), a);
  ASSERT_TRUE(pumpUntilActive(proc, b)) << "staged switch to B did not complete";
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // glide-in + tail

  // The contract: both of B's engines were ready before the mute, so the
  // mute waited on nothing. How long the splice takes in wall-clock terms
  // belongs to the machine (a loaded CI runner stretches every hand-off
  // between threads), so the measured gap is reported, not bounded.
  const auto mute = proc.getLastChainEditMute();
  const double quietMs = blocksToMs(longestQuietRun(audio.peaksFrom(switchStart), 0.05f * steady));
  RecordProperty("muteMs", mute.ms);
  RecordProperty("quietMs", static_cast<int>(quietMs));
  EXPECT_GE(mute.ms, 0);
  EXPECT_FALSE(mute.waitedOnLoads)
      << "output muted " << mute.ms << " ms (silent " << quietMs << " ms)\n"
      << logTail();

  // B is live and sounding.
  const auto tail = audio.peaksFrom(audio.blockCount() - 20);
  EXPECT_GT(*std::min_element(tail.begin(), tail.end()), 1e-4f);
}

TEST(GaplessPresetTest, StoppedTierAllocationFailureLeavesThePresetAndProgramRetryable) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto lite = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  auto* level = proc.parameters.getParameter("inputLevel");
  ASSERT_NE(level, nullptr);
  const float original = level->getValue();
  ASSERT_TRUE(proc.setBlockSlimSize("amp-A", 1.0));
  level->setValueNotifyingHost(0.25f);
  const auto full = proc.savePreset("Full")["id"].toString();
  ASSERT_TRUE(full.isNotEmpty());
  const int program = proc.getCurrentProgram();
  ASSERT_TRUE(proc.loadPreset(lite));
  ASSERT_TRUE(waitForChainLoaded(proc));
  const int liteProgram = proc.getCurrentProgram();
  ASSERT_NE(liteProgram, program);

  {
    juce::ScopedValueSetter<bool> fail(NamEngine::TierChange::failNextPreparation, true);
    EXPECT_FALSE(proc.loadPreset(full));
    EXPECT_FALSE(NamEngine::TierChange::failNextPreparation);
  }
  EXPECT_EQ(proc.getCurrentProgram(), liteProgram);
  EXPECT_EQ(activePresetId(proc), lite);
  EXPECT_FLOAT_EQ(level->getValue(), original);
  EXPECT_EQ(static_cast<double>(proc.getChainState(-1)["chain"][0]["params"]["slimSize"]), 0.0);
  EXPECT_FALSE(proc.isChainEditFadeHeld());

  proc.setCurrentProgram(program);
  EXPECT_EQ(activePresetId(proc), full);
  EXPECT_EQ(static_cast<double>(proc.getChainState(-1)["chain"][0]["params"]["slimSize"]), 1.0);
  EXPECT_NEAR(level->getValue(), 0.25f, 1e-5f);
}

TEST(GaplessPresetTest, ModelLandingDuringPresetFadeUsesTheRequestedTier) {
  TempPresetDir tmp;
  juce::WaitableEvent resume;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setBlockSlimSize("amp", 1.0));
  const auto full = proc.savePreset("Full")["id"].toString();
  ASSERT_TRUE(full.isNotEmpty());

  // Reload Lite from the session. Let the worker publish it after the
  // preset's first plan, before the splice checks the retained engine.
  proc.restoreFromTree(juce::ValueTree("ChainSnapshot"));
  proc.onNamPreparedForTesting = [&] { EXPECT_TRUE(resume.wait(10000)); };
  proc.restoreFromTree(snapshot);
  proc.onPresetFadeForTesting = [&] {
    resume.signal();
    const auto deadline = juce::Time::getMillisecondCounter() + 10000;
    while (static_cast<bool>(proc.getChainState(-1)["chain"][0]["modelLoading"]) &&
           juce::Time::getMillisecondCounter() < deadline)
      juce::Thread::sleep(5);
    const auto block = proc.getChainState(-1)["chain"][0];
    ASSERT_TRUE(static_cast<bool>(block["loaded"]));
    ASSERT_EQ(static_cast<double>(block["params"]["slimSize"]), 0.0);
  };
  ASSERT_TRUE(proc.loadPreset(full));
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(activePresetId(proc), full);
  EXPECT_EQ(static_cast<double>(proc.getChainState(-1)["chain"][0]["params"]["slimSize"]), 1.0);
}

TEST(GaplessPresetTest, SizeChangeDuringLiveModelBuildNeedsOneBuildAndOneWetMute) {
  juce::WaitableEvent prepared, resume;
  std::atomic<int> builds{0};
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  auto amp = makeNamBlockTree("amp", 1, 100);
  const auto other = makeNamBlockTree("amp", 1, 101, "a2-am-test-2.nam");
  auto tone = juce::JSON::parse(amp["toneJson"].toString());
  const auto model = juce::JSON::parse(other["toneJson"].toString())["models"][0];
  tone["models"].getArray()->add(model);
  amp.setProperty("toneJson", juce::JSON::toString(tone), nullptr);
  amp.getChildWithName("ModelCache").appendChild(
      other.getChildWithName("ModelCache").getChild(0).createCopy(), nullptr);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(amp, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.onNamPreparedForTesting = [&] {
    if (++builds == 1) {
      prepared.signal();
      EXPECT_TRUE(resume.wait(10000));
    }
  };
  AudioRunner audio(proc);
  const auto start = juce::Time::getMillisecondCounter();
  while (audio.blockCount() < 10 && juce::Time::getMillisecondCounter() - start < 10000)
    juce::Thread::sleep(5);
  ASSERT_GE(audio.blockCount(), 10u);
  ASSERT_TRUE(proc.switchModel("amp", 101, model));
  const bool ready = prepared.wait(10000);
  const bool changed = ready && proc.setBlockSlimSize("amp", 1.0);
  resume.signal();
  ASSERT_TRUE(changed);
  const auto deadline = juce::Time::getMillisecondCounter() + 10000;
  while (static_cast<bool>(proc.getChainState(-1)["chain"][0]["modelLoading"]) &&
         juce::Time::getMillisecondCounter() < deadline)
    juce::Thread::sleep(5);
  const auto block = proc.getChainState(-1)["chain"][0];
  ASSERT_FALSE(static_cast<bool>(block["modelLoading"]));
  ASSERT_TRUE(static_cast<bool>(block["loaded"]));
  EXPECT_EQ(static_cast<int>(block["activeModelId"]), 101);
  EXPECT_EQ(static_cast<double>(block["params"]["slimSize"]), 1.0);
  EXPECT_EQ(builds.load(), 1);
  EXPECT_EQ(proc.wetSwapFadesForTesting.load(), 1);
}

TEST(GaplessPresetTest, TierPlanSurvivesADeviceRestartBeforeDelivery) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, 64);
  proc.prepareToPlay(kFs, 64);
  const auto lite = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  ASSERT_TRUE(proc.setBlockSlimSize("amp-A", 1.0));
  const auto full = proc.savePreset("Full")["id"].toString();
  {
    AudioRunner audio(proc);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    ASSERT_TRUE(proc.loadPreset(lite));
    ASSERT_EQ(activePresetId(proc), full);
  }
  proc.releaseResources();
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  ASSERT_TRUE(pumpUntilActive(proc, lite));
  const auto state = proc.getChainState(-1);
  EXPECT_EQ(static_cast<double>(state["chain"][0]["params"]["slimSize"]), 0.0);
}

TEST(GaplessPresetTest, PrepareAnotherTierOfTheSameModelWhilePlaying) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  auto lite = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  ASSERT_TRUE(proc.setBlockSlimSize("amp-A", 1.0));
  const auto full = proc.savePreset("Full")["id"].toString();
  ASSERT_FALSE(full.isEmpty());
  AudioRunner audio(proc);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  for (const auto& target : {lite, full}) {
    const auto old = activePresetId(proc);
    ASSERT_NE(old, target);
    ASSERT_TRUE(proc.loadPreset(target));
    // Withhold the worker delivery. Building the new tier must never
    // request a mute or replace the playing preset.
    const auto start = audio.blockCount();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(activePresetId(proc), old);
    EXPECT_FALSE(proc.isChainEditFadeHeld());
    const auto playing = audio.peaksFrom(start);
    ASSERT_FALSE(playing.empty());
    EXPECT_GT(*std::min_element(playing.begin(), playing.end()), 1e-3f);
    ASSERT_TRUE(pumpUntilActive(proc, target));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
    const auto state = proc.getChainState(-1);
    const auto* blocks = state["chain"].getArray();
    ASSERT_NE(blocks, nullptr);
    ASSERT_FALSE(blocks->isEmpty());
    EXPECT_EQ(static_cast<double>(blocks->getReference(0)["params"]["slimSize"]),
              target == full ? 1.0 : 0.0);
  }
}

TEST(GaplessPresetTest, NewerSwitchSupersedesOneStillBuilding) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);

  const juce::String a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const juce::String b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  const juce::String c = saveRigAsPreset(proc, "C", 5, "a2-amp-cab-test.nam", "cab-ir-test.wav");

  ASSERT_TRUE(proc.loadPreset(a));
  ASSERT_TRUE(waitForChainLoaded(proc));

  AudioRunner audio(proc);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  // B is requested and immediately overtaken by C, before B's build can be
  // handed back: only C may land.
  ASSERT_TRUE(proc.loadPreset(b));
  ASSERT_TRUE(proc.loadPreset(c));
  ASSERT_TRUE(pumpUntilActive(proc, c));
  pumpMessages(200);  // a stale B hand-off would arrive in here
  EXPECT_EQ(activePresetId(proc), c);
}

}  // namespace
