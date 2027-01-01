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

bool pumpUntilSceneReady(const auto& ready) {
  const auto deadline = juce::Time::getMillisecondCounter() + 20000;
  while (!ready()) {
    if (juce::Time::getMillisecondCounter() >= deadline)
      return false;
    pumpMessages(1);
  }
  return true;
}

TEST(SceneTest, StagedPostPresetKeepsAudioRunningAcrossSpreadSceneChanges) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto plain = saveRigAsPreset(proc, "Plain", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  proc.parameters.getParameter("spreadEnabled")->setValueNotifyingHost(1.0f);
  proc.parameters.getParameter("spreadOffset")->setValueNotifyingHost(1.0f);
  proc.parameters.getParameter("spreadWobbleEnabled")->setValueNotifyingHost(0.0f);
  ASSERT_TRUE(proc.storeScene(0, "Post"));
  proc.setSpreadPre(true);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.storeScene(1, "Pre"));
  ASSERT_TRUE(proc.recallScene(0));
  const auto song = proc.savePreset("Song")["id"].toString();
  ASSERT_TRUE(song.isNotEmpty());

  // The new preset uses the very same amp. Its previous one-voice engine
  // cannot cover the new bank, so this must go through the stage worker.
  proc.restoreFromTree(juce::ValueTree("ChainSnapshot"));
  ASSERT_TRUE(proc.loadPreset(plain));
  ASSERT_TRUE(waitForChainLoaded(proc));
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= 20; }));
  ASSERT_TRUE(proc.loadPreset(song));
  EXPECT_EQ(activePresetId(proc), plain);
  ASSERT_TRUE(pumpUntilActive(proc, song));
  const auto settle = audio.blockCount() + 40;
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= settle; }));
  const auto start = audio.blockCount();
  const auto baseline = audio.peaksFrom(start - 10);
  const float steady = *std::min_element(baseline.begin(), baseline.end());
  ASSERT_GT(steady, 1e-3f);
  for (const int index : {1, 0, 1, 0}) {
    ASSERT_TRUE(proc.recallScene(index));
    EXPECT_FALSE(proc.isChainEditFadeHeld());
    EXPECT_EQ(proc.namEngineVoiceCount("amp-Plain"), index == 1 ? 2 : 1);
    const auto next = audio.blockCount() + 40;
    ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= next; }));
  }
  const auto peaks = audio.peaksFrom(start);
  EXPECT_GT(*std::min_element(peaks.begin(), peaks.end()), 0.05f * steady);
}

TEST(SceneTest, ProgramAndSceneOnOnePedalRecallTheDestinationAndCancelStaleRequests) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  auto* output = proc.parameters.getParameter("outputLevel");
  output->setValueNotifyingHost(0.35f);
  ASSERT_TRUE(proc.storeScene(0, "Verse"));
  output->setValueNotifyingHost(0.6f);
  ASSERT_TRUE(proc.storeScene(1, "Chorus"));
  const auto b = proc.savePreset("B")["id"].toString();
  ASSERT_TRUE(b.isNotEmpty());
  const int programB = proc.getCurrentProgram();
  ASSERT_TRUE(proc.loadPreset(a));
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("sceneA", 31));
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= 2; }));
  juce::MidiBuffer pedal;
  pedal.addEvent(juce::MidiMessage::programChange(1, programB), 0);
  pedal.addEvent(juce::MidiMessage::controllerEvent(1, 31, 127), 1);
  proc.midiMapper.processMidi(pedal);
  ASSERT_TRUE(pumpUntilSceneReady([&] {
    return activePresetId(proc) == b && !proc.isChainEditFadeHeld() &&
           static_cast<int>(proc.getChainState(-1)["activeScene"]) == 0;
  }));
  EXPECT_NEAR(output->getValue(), 0.35f, 1e-5f);

  // Supersede the request before the stage thread can hand A back to
  // the message loop. A queued scene must never land on the next rig.
  ASSERT_TRUE(proc.loadPreset(a));
  proc.midiMapper.onSceneRecall(0);
  ASSERT_TRUE(proc.loadPreset(b));
  ASSERT_TRUE(pumpUntilActive(proc, b));
  pumpMessages();
  EXPECT_EQ(static_cast<int>(proc.getChainState(-1)["activeScene"]), 1);
  EXPECT_NEAR(output->getValue(), 0.6f, 1e-5f);

  // An empty program slot must not recall Verse on the current rig.
  // A separate tuner stomp in the same dispatch must still get through.
  bool tunerFired = false;
  proc.midiMapper.onTunerToggle = [&] { tunerFired = true; };
  ASSERT_TRUE(proc.midiMapper.setCcMapping("tuner", 32));
  pedal.clear();
  pedal.addEvent(juce::MidiMessage::programChange(1, 127), 0);
  pedal.addEvent(juce::MidiMessage::controllerEvent(1, 31, 127), 1);
  pedal.addEvent(juce::MidiMessage::controllerEvent(1, 32, 127), 2);
  proc.midiMapper.processMidi(pedal);
  ASSERT_TRUE(pumpUntilSceneReady([&] { return tunerFired; }));
  proc.midiMapper.onTunerToggle = {};
  EXPECT_EQ(activePresetId(proc), b);
  EXPECT_EQ(static_cast<int>(proc.getChainState(-1)["activeScene"]), 1);
  EXPECT_NEAR(output->getValue(), 0.6f, 1e-5f);

  // A later scene-only press still applies to the current rig.
  pedal.clear();
  pedal.addEvent(juce::MidiMessage::controllerEvent(1, 31, 127), 0);
  proc.midiMapper.processMidi(pedal);
  ASSERT_TRUE(pumpUntilSceneReady([&] {
    return static_cast<int>(proc.getChainState(-1)["activeScene"]) == 0;
  }));
  EXPECT_NEAR(output->getValue(), 0.35f, 1e-5f);
}

TEST(SceneTest, StereoIrChangesUseTheEditFadeForTheImageAndDownstreamAmp) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("space", 1, 100, "reverb-ir-stereo-test.wav", "space"), nullptr);
  lane.appendChild(makeNamBlockTree("amp", 2, 200), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.storeScene(2, "Through amp"));
  ASSERT_TRUE(proc.setBlockParam("amp", "enabled", 0));
  ASSERT_TRUE(proc.setBlockIrStereo("space", false));
  ASSERT_TRUE(proc.storeScene(1, "Narrow"));
  ASSERT_TRUE(proc.setBlockIrStereo("space", true));
  ASSERT_TRUE(proc.storeScene(0, "Wide"));
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= 20; }));
  for (const int index : {1, 0, 2, 0}) {
    const auto before = audio.blockCount();
    ASSERT_TRUE(proc.recallScene(index));
    EXPECT_GT(audio.blockCount(), before);
    EXPECT_EQ(static_cast<bool>(proc.getChainState(-1)["stereoIrActive"]), index == 0);
    // Let the output reach unity so the next 6 ms glide spans two callbacks.
    const auto after = audio.blockCount();
    ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= after + 4; }));
  }
}

TEST(SceneTest, RemovingASpillingReverbCompletesTheWetMuteBeforeDetaching) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("space", 1, 100, "reverb-ir-mono-test.wav", "space"), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setBlockParam("space", "enabled", 0));
  ASSERT_TRUE(proc.storeScene(0, "Dry"));
  ASSERT_TRUE(proc.setBlockParam("space", "enabled", 1));
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= 40; }));
  ASSERT_TRUE(proc.recallScene(0));
  const auto start = audio.blockCount();
  // Bypass has settled after 12 blocks, with the IR still decaying.
  ASSERT_TRUE(pumpUntilSceneReady([&] { return audio.blockCount() >= start + 12; }));
  const auto before = audio.blockCount();
  ASSERT_TRUE(proc.removeChainBlock("space"));
  // At 48 kHz the 6 ms return fade spans more than one 256-frame
  // callback. At least the first one has returned before the splice.
  EXPECT_GT(audio.blockCount(), before);
  EXPECT_EQ(proc.getChainState(-1)["chain"][0]["kind"].toString(), "insert");
}

}  // namespace
