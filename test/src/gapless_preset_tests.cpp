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
#include <functional>
#include <limits>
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

struct LivePlayHead final : juce::AudioPlayHead {
  PositionInfo position;
  bool available = true;
  mutable int reads = 0;
  std::function<void()> onRead;

  juce::Optional<PositionInfo> getPosition() const override {
    ++reads;
    if (onRead)
      onRead();
    if (!available)
      return {};
    return position;
  }
};

int renderClockBlock(TONE3000Processor& proc, int samples = kBlock) {
  juce::AudioBuffer<float> audio(2, samples);
  audio.clear();
  juce::MidiBuffer midi;
  proc.processBlock(audio, midi);
  return proc.liveClockMs();
}

TEST(GaplessPresetTest, LiveClockFollowsHostPlayStopSeekAndLoop) {
  LivePlayHead host;
  TONE3000Processor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  proc.setPlayHead(&host);
  ASSERT_TRUE(proc.liveUsesHostClock());
  EXPECT_EQ(renderClockBlock(proc), -1);
  EXPECT_EQ(host.reads, 0);

  proc.enableLiveClock(true);
  host.position.setTimeInSeconds(12.375);
  EXPECT_EQ(renderClockBlock(proc), -1);
  host.position.setIsRecording(true);
  EXPECT_EQ(renderClockBlock(proc), 12375);
  host.position.setIsRecording(false);
  host.position.setIsPlaying(true);
  EXPECT_EQ(renderClockBlock(proc), 12375);
  host.position.setTimeInSeconds(41.5);
  EXPECT_EQ(renderClockBlock(proc), 41500);
  host.position.setIsLooping(true);
  host.position.setTimeInSeconds(0.0);
  EXPECT_EQ(renderClockBlock(proc), 0);
  host.position.setTimeInSeconds({});
  host.position.setTimeInSamples(72000);
  EXPECT_EQ(renderClockBlock(proc), 1500);
  host.position.setIsPlaying(false);
  EXPECT_EQ(renderClockBlock(proc), -1);

  // Hosts can deliver transport changes in a parameter-only callback.
  host.position.setIsPlaying(true);
  EXPECT_EQ(renderClockBlock(proc), 1500);
  host.position.setIsPlaying(false);
  EXPECT_EQ(renderClockBlock(proc, 0), -1);

  // Force a disarm and re-arm inside the read. The new run has the same
  // initial time (-1), but must never receive the old callback's position.
  host.position.setIsPlaying(true);
  host.onRead = [&] {
    proc.enableLiveClock(false);
    proc.enableLiveClock(true);
  };
  EXPECT_EQ(renderClockBlock(proc), -1);
  host.onRead = {};
  EXPECT_EQ(renderClockBlock(proc), 1500);
  proc.enableLiveClock(false);
  EXPECT_EQ(proc.liveClockMs(), -1);
  const int reads = host.reads;
  EXPECT_EQ(renderClockBlock(proc), -1);
  EXPECT_EQ(host.reads, reads);
}

TEST(GaplessPresetTest, LiveClockDistinguishesPrerollFromMissingOrInvalidTime) {
  LivePlayHead host;
  TONE3000Processor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  proc.enableLiveClock(true);
  EXPECT_EQ(renderClockBlock(proc), -2);  // no playhead
  proc.setPlayHead(&host);
  host.available = false;
  EXPECT_EQ(renderClockBlock(proc), -2);  // no transport report
  host.available = true;
  host.position.setIsPlaying(true);
  EXPECT_EQ(renderClockBlock(proc), -2);  // playing without a timeline
  host.position.setTimeInSamples(-1);
  EXPECT_EQ(renderClockBlock(proc), -1);
  host.position.setTimeInSamples({});
  host.position.setTimeInSeconds(-0.0001);
  EXPECT_EQ(renderClockBlock(proc), -1);
  for (const double seconds : {std::numeric_limits<double>::quiet_NaN(),
                               std::numeric_limits<double>::infinity(), 1.0e10}) {
    host.position.setTimeInSeconds(seconds);
    EXPECT_EQ(renderClockBlock(proc), -2);
  }
  host.position.setTimeInSamples(24000);
  EXPECT_EQ(renderClockBlock(proc), 500);  // still a usable sample position
  host.position.setTimeInSeconds(1.0);
  EXPECT_EQ(renderClockBlock(proc), 1000);
  proc.releaseResources();
  EXPECT_EQ(proc.liveClockMs(), -1);
}

TEST(GaplessPresetTest, LiveClockStandaloneCountsRenderedSamplesAndRearmsBetweenBlocks) {
  LivePlayHead host;
  juce::AudioProcessor::setTypeOfNextNewPlugin(juce::AudioProcessor::wrapperType_Standalone);
  TONE3000Processor proc;
  juce::AudioProcessor::setTypeOfNextNewPlugin(juce::AudioProcessor::wrapperType_Undefined);
  proc.setPlayHead(&host);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  ASSERT_FALSE(proc.liveUsesHostClock());
  EXPECT_EQ(renderClockBlock(proc), -1);
  proc.enableLiveClock(true);
  EXPECT_EQ(proc.liveClockMs(), -1);
  EXPECT_EQ(renderClockBlock(proc, 240), 0);
  EXPECT_EQ(renderClockBlock(proc, 192), 5);
  proc.enableLiveClock(true);
  EXPECT_EQ(renderClockBlock(proc, 48), 9);
  proc.releaseResources();
  EXPECT_EQ(proc.liveClockMs(), -1);
  proc.setPlayConfigDetails(2, 2, 96000.0, kBlock);
  proc.prepareToPlay(96000.0, kBlock);
  EXPECT_EQ(renderClockBlock(proc, 192), 10);
  EXPECT_EQ(renderClockBlock(proc, 192), 12);
  proc.enableLiveClock(false);
  proc.enableLiveClock(true);
  EXPECT_EQ(proc.liveClockMs(), -1);
  EXPECT_EQ(renderClockBlock(proc, 192), 0);
  EXPECT_EQ(renderClockBlock(proc, 192), 2);
  EXPECT_EQ(host.reads, 0);
}

TEST(GaplessPresetTest, LiveClockLeavesAudioAndMidiUntouched) {
  LivePlayHead host;
  host.position.setIsPlaying(true);
  host.position.setTimeInSeconds(4.0);
  const auto sine = makeSine(kBlock, 250.0, 0.25f);
  auto render = [&](bool armed) {
    TONE3000Processor proc;
    proc.setPlayConfigDetails(2, 2, kFs, kBlock);
    proc.prepareToPlay(kFs, kBlock);
    proc.setPlayHead(&host);
    proc.enableLiveClock(armed);
    juce::AudioBuffer<float> audio(2, kBlock);
    for (int c = 0; c < 2; ++c)
      audio.copyFrom(c, 0, sine.data(), kBlock);
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 99), 17);
    proc.processBlock(audio, midi);
    EXPECT_EQ(proc.liveClockMs(), armed ? 4000 : -1);
    EXPECT_EQ(midi.getNumEvents(), 1);
    for (const auto event : midi) {
      EXPECT_EQ(event.samplePosition, 17);
      EXPECT_TRUE(event.getMessage().isControllerOfType(11));
      EXPECT_EQ(event.getMessage().getControllerValue(), 99);
    }
    return audio;
  };
  const auto baseline = render(false);
  const auto armed = render(true);
  ASSERT_GT(baseline.getMagnitude(0, kBlock), 0.0f);
  for (int c = 0; c < 2; ++c)
    EXPECT_TRUE(std::equal(baseline.getReadPointer(c), baseline.getReadPointer(c) + kBlock,
                           armed.getReadPointer(c)));
}

juce::Result prepareLive(TONE3000Processor& proc, const juce::String& id) {
  bool delivered = false;
  auto result = juce::Result::fail("Timeout");
  proc.prepareLivePreset(id, [&](juce::Result reply) {
    EXPECT_TRUE(juce::MessageManager::getInstance()->isThisTheMessageThread());
    result = reply;
    delivered = true;
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!delivered && std::chrono::steady_clock::now() < deadline) pumpMessages();
  if (!delivered) proc.prepareLivePreset({}, {});
  EXPECT_TRUE(delivered);
  return result;
}

TEST(GaplessPresetTest, PreparedLiveChangeDoesNotLogOrWaitForAReleaseJob) {
  // A file logger may block on every line. Count synchronous writes rather
  // than asserting a wall-clock budget on a shared runner.
  struct LogProbe final : juce::Logger {
    juce::Logger* previous = getCurrentLogger();
    const std::thread::id caller = std::this_thread::get_id();
    int writes = 0;
    bool watching = false;
    LogProbe() { setCurrentLogger(this); }
    ~LogProbe() override { setCurrentLogger(previous); }
    void logMessage(const juce::String&) override {
      if (std::this_thread::get_id() == caller && watching) ++writes;
    }
  } log;
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  // Gear overrides length on this short IR. Classification must still
  // happen, but its diagnostic must not block a prepared transition.
  const auto original = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto store = proc.presetStoreForTransfer();
  auto preset = store.load(original);
  auto lane = preset.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
  const auto cab = lane.getChildWithProperty("id", "cab-A");
  ASSERT_TRUE(cab.isValid());
  lane.removeChild(cab, nullptr);
  lane.appendChild(makeIrBlockTree("cab-A", 2, 101, "cab-ir-test.wav", "space"), nullptr);
  const auto a = store.save("Space", preset).id;
  ASSERT_TRUE(a.isNotEmpty());
  const auto b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilActive(proc, b));
  ASSERT_TRUE(prepareLive(proc, a).wasOk());
  const int jobs = proc.releaseJobsForTesting.load();
  log.watching = true;
  const bool played = proc.playLivePreset(a);
  const bool held = proc.isChainEditFadeHeld();
  log.watching = false;
  EXPECT_TRUE(played);
  EXPECT_FALSE(held);
  EXPECT_EQ(proc.releaseJobsForTesting.load(), jobs);
  EXPECT_EQ(log.writes, 0);
  EXPECT_EQ(activePresetId(proc), a);
  EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
}

TEST(GaplessPresetTest, TimedLiveCueRechecksTransportAfterWaitingForAudio) {
  TempPresetDir tmp;
  LivePlayHead host;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  proc.setPlayHead(&host);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  ASSERT_TRUE(pumpUntilActive(proc, b));
  proc.enableLiveClock(true);
  ASSERT_TRUE(prepareLive(proc, a).wasOk());
  host.position.setIsPlaying(true);
  host.position.setTimeInSeconds(1.0);
  ASSERT_EQ(renderClockBlock(proc), 1000);
  // There is no Stop callback. Let the fade exhaust its wait for audio.
  EXPECT_FALSE(proc.playLivePreset(a, {1000, 2000}));
  EXPECT_EQ(proc.liveClockMs(), -1);
  EXPECT_EQ(activePresetId(proc), b);

  for (int target : {-1, 999, 2000, 1500}) {
    ASSERT_TRUE(prepareLive(proc, a).wasOk());
    host.position.setIsPlaying(true);
    host.position.setTimeInSeconds(1.0);
    ASSERT_EQ(renderClockBlock(proc), 1000);

    // Advance the transport only after the switch has requested a fade.
    bool observed = false;
    std::thread audio([&] {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!proc.isChainEditFadeHeld())
        if (std::chrono::steady_clock::now() >= deadline) return;
      observed = true;
      host.position.setIsPlaying(target >= 0);
      host.position.setTimeInSeconds(target / 1000.0);
      renderClockBlock(proc, 0);
      for (int i = 0; i < 4; ++i) renderClockBlock(proc);
    });
    const bool played = proc.playLivePreset(a, {1000, 2000});
    audio.join();
    ASSERT_TRUE(observed);
    const bool valid = target == 1500;
    EXPECT_EQ(played, valid) << target;
    EXPECT_EQ(activePresetId(proc), valid ? a : b) << target;
  }
}

TEST(GaplessPresetTest, LivePreflightIsSilentCancellableAndConsumedOnce) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  AudioRunner audio(proc);
  ASSERT_TRUE(pumpUntilActive(proc, b));
  proc.prepareLivePreset(b, [](juce::Result) { ADD_FAILURE() << "cancelled callback"; });
  proc.prepareLivePreset({}, {});
  const auto ready = prepareLive(proc, a);
  ASSERT_TRUE(ready.wasOk()) << ready.getErrorMessage();
  EXPECT_EQ(activePresetId(proc), b);
  EXPECT_FALSE(proc.isChainEditFadeHeld());
  EXPECT_FALSE(proc.playLivePreset(b));
  ASSERT_TRUE(proc.playLivePreset(a));
  EXPECT_FALSE(proc.playLivePreset(a));
  ASSERT_TRUE(pumpUntilActive(proc, a));
  ASSERT_TRUE(prepareLive(proc, b).wasOk());
  ASSERT_TRUE(proc.loadPreset(a));
  EXPECT_FALSE(proc.playLivePreset(b)) << "A newer host request owns the rig";
}

TEST(GaplessPresetTest, LiveCueUsesTheDestinationTierAndRoutingAtTheSplice) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto mono = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");

  // Keep the block, tone and model ids across the whole set. The dormant
  // right lane also needs fresh engines when stereo brings it back.
  const auto store = proc.presetStoreForTransfer();
  auto preset = store.load(mono);
  auto snapshot = preset.getChildWithName("ChainSnapshot");
  auto amp = snapshot.getChildWithName("ChainBlocks").getChildWithProperty("type", "nam");
  ASSERT_TRUE(amp.isValid());
  amp.setProperty("slimSize", 1.0, nullptr);
  auto right = snapshot.getChildWithName("RightChainBlocks");
  ASSERT_TRUE(right.isValid());
  right.appendChild(makeNamBlockTree("right-amp", 7, 700), nullptr);
  right.appendChild(makeIrBlockTree("right-cab", 8, 800), nullptr);
  const auto full = store.save("Full", preset).id;
  snapshot.setProperty("spreadPre", true, nullptr);
  const auto spread = store.save("Pre", preset).id;
  snapshot.setProperty("stereoEnabled", true, nullptr);
  const auto stereo = store.save("Stereo", preset).id;

  AudioRunner audio(proc);
  pumpMessages(300);
  const auto start = audio.blockCount();
  ASSERT_TRUE(prepareLive(proc, full).wasOk());
  pumpMessages(100);
  const auto playing = audio.peaksFrom(start);
  ASSERT_FALSE(playing.empty());
  EXPECT_GT(*std::min_element(playing.begin(), playing.end()), 1e-4f);
  EXPECT_EQ(activePresetId(proc), mono);

  auto play = [&](const juce::String& id, int voices, double size) {
    ASSERT_TRUE(proc.playLivePreset(id));
    // Check immediately so a late background rebuild cannot pass the test.
    EXPECT_EQ(proc.namEngineVoiceCount("amp-A"), voices);
    const auto state = proc.getChainState(-1);
    EXPECT_EQ(static_cast<double>(state["chain"][0]["params"]["slimSize"]), size);
    ASSERT_TRUE(pumpUntilActive(proc, id));
    EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads) << logTail();
  };
  play(full, 1, 1.0);
  ASSERT_TRUE(prepareLive(proc, spread).wasOk());
  play(spread, 2, 1.0);
  EXPECT_TRUE(proc.isSpreadPre());
  ASSERT_TRUE(prepareLive(proc, stereo).wasOk());
  play(stereo, 1, 1.0);
  EXPECT_TRUE(proc.isStereoMode());
  EXPECT_EQ(proc.namEngineVoiceCount("right-amp"), 1);
  proc.setInputMode(TONE3000Processor::InputMode::DualMono);
  ASSERT_TRUE(prepareLive(proc, mono).wasOk());
  play(mono, 2, 0.0);
  EXPECT_FALSE(proc.isStereoMode());
  EXPECT_FALSE(proc.isSpreadPre());
}

TEST(GaplessPresetTest, LiveDoesNotAmplifyAReflectionFromThePreviousCue) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.setNonRealtime(true);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
  left.appendChild(makeIrBlockTree("room", 1, 100, "reverb-ir-mono-test.wav", "space"), nullptr);
  rig.appendChild(left, nullptr);
  proc.restoreFromTree(rig);
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  ASSERT_TRUE(proc.setBlockParam("room", "mix", 1.0f));
  ASSERT_TRUE(proc.setBlockParam("room", "inputGain", 0.0f));
  ASSERT_TRUE(proc.setBlockParam("room", "outputGain", 1.0f));
  const auto target = proc.savePreset("Return")["id"].toString();
  ASSERT_TRUE(proc.setBlockParam("room", "mix", 0.0f));
  ASSERT_TRUE(proc.setBlockParam("room", "inputGain", 0.5f));
  ASSERT_TRUE(proc.setBlockParam("room", "outputGain", 0.5f));
  ASSERT_TRUE(prepareLive(proc, target).wasOk());
  std::vector<float> note(32 * kBlock);
  note.back() = 0.5f;
  processStereo(proc, note, kBlock);
  letAudioGoIdle();
  // The host can echo all the incoming trims before the next callback.
  // They have not yet been applied to the audio already inside the IR.
  ASSERT_TRUE(proc.setBlockParam("room", "mix", 1.0f));
  ASSERT_TRUE(proc.setBlockParam("room", "inputGain", 0.0f));
  ASSERT_TRUE(proc.setBlockParam("room", "outputGain", 1.0f));
  ASSERT_TRUE(proc.playLivePreset(target));
  const auto tail = processStereo(proc, std::vector<float>(96 * kBlock), kBlock).first;
  float peak = 0;
  for (size_t i = 32 * kBlock; i < tail.size(); ++i)
    peak = std::max(peak, std::abs(tail[i]));
  EXPECT_LT(peak, 1.0e-4f);
}

void checkLiveRightGains(float inputDb, float outputDb, bool reuse, bool enabled = true) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto mono = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto store = proc.presetStoreForTransfer();
  auto preset = store.load(mono);
  auto snapshot = preset.getChildWithName("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  auto right = snapshot.getChildWithName("RightChainBlocks");
  ASSERT_TRUE(right.isValid());
  auto cab = makeIrBlockTree("right-cab", 8, 800);
  right.appendChild(cab, nullptr);
  if (reuse) {
    const auto unity = store.save("Unity", preset).id;
    ASSERT_TRUE(prepareLive(proc, unity).wasOk());
    ASSERT_TRUE(proc.playLivePreset(unity));
    ASSERT_TRUE(pumpUntilActive(proc, unity));
    ASSERT_TRUE(proc.isStereoMode());
  }
  cab.setProperty("mix", 0.0, nullptr);  // isolate post-mix gain from the IR response
  cab.setProperty("enabled", enabled, nullptr);
  cab.setProperty("inputGain", 0.5f + inputDb / 48.0f, nullptr);
  cab.setProperty("outputGain", 0.5f + outputDb / 48.0f, nullptr);
  const auto stereo = store.save("Stereo", preset).id;
  ASSERT_TRUE(prepareLive(proc, stereo).wasOk());
  ASSERT_TRUE(proc.playLivePreset(stereo));
  ASSERT_TRUE(pumpUntilActive(proc, stereo));

  // The block meters precede the output switch ramp. A glide from unity
  // can expose a cut as a loud burst once the 6 ms fade ends.
  proc.getParameters().getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  const auto sine = makeSine(kBlock, 250.0, 0.25f);
  juce::AudioBuffer<float> buffer(2, kBlock);
  juce::MidiBuffer midi;
  auto process = [&] {
    for (int c = 0; c < 2; ++c)
      buffer.copyFrom(c, 0, sine.data(), kBlock);
    proc.processBlock(buffer, midi);
  };
  const float sourceDb = juce::Decibels::gainToDecibels(0.25f);
  for (int i = 0; i < 13; ++i) {
    process();
    const auto levels = proc.getMeterLevels()["blocks"]["right-cab"];
    ASSERT_TRUE(levels.isObject());
    EXPECT_NEAR(static_cast<float>(levels["in"]), enabled ? sourceDb + inputDb : -60.0f, 0.1f) << i;
    EXPECT_NEAR(static_cast<float>(levels["out"]), enabled ? sourceDb + outputDb : -60.0f, 0.1f) << i;
  }
}

TEST(GaplessPresetTest, LiveStartsFreshAndReusedRightBlocksAtSavedTrims) {
  checkLiveRightGains(4.8f, 2.4f, false);
  checkLiveRightGains(-12.0f, -24.0f, false);
  checkLiveRightGains(-12.0f, -24.0f, true);
  checkLiveRightGains(0.0f, 24.0f, true, false);
}

// Pause a real model job after it has its result but before it can request
// a fade. Reuse both ids, once in place and once after removing the block.
void playOverPendingLoad(bool removeBlock, bool live = true) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto store = proc.presetStoreForTransfer();
  auto preset = store.load(a);
  auto amp = preset.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks")
                 .getChildWithProperty("id", "amp-A");
  ASSERT_TRUE(amp.isValid());
  amp.setProperty("slimSize", 1.0, nullptr);
  const auto b = store.save("Full", preset).id;
  if (live) {
    ASSERT_TRUE(prepareLive(proc, b).wasOk());
    ASSERT_TRUE(store.remove(b));  // Only the preloaded cue can play.
  }

  struct Barrier {
    juce::WaitableEvent reached, resume;
    std::atomic<bool> timedOut{false};
  };
  auto barrier = std::make_shared<Barrier>();
  proc.beforeModelFadeForTesting = [barrier] {
    barrier->reached.signal();
    if (!barrier->resume.wait(10000))
      barrier->timedOut.store(true);
  };
  auto tone = juce::JSON::parse(amp["toneJson"].toString());
  auto model = tone["models"][0];
  ASSERT_TRUE(model.isObject());
  if (removeBlock || !live) {
    // A missing local file exercises the late download failure path.
    const auto missing = tmp.dir.getChildFile(juce::Uuid().toString() + ".nam");
    model.getDynamicObject()->setProperty("model_url", juce::URL(missing).toString(false));
    ASSERT_TRUE(proc.swapTone("amp-A", juce::JSON::toString(tone)));
  } else {
    ASSERT_TRUE(proc.switchModel("amp-A", 100, model));  // cached Lite bank
  }
  ASSERT_TRUE(barrier->reached.wait(10000));
  ASSERT_TRUE(static_cast<bool>(proc.getChainState(-1)["chain"][0]["modelLoading"]));
  if (removeBlock)
    ASSERT_TRUE(proc.removeChainBlock("amp-A"));

  AudioRunner audio(proc);
  // An ordinary recall stages only during playback.
  for (int i = 0; i < 200 && audio.blockCount() < 4; ++i)
    pumpMessages();
  ASSERT_GE(audio.blockCount(), 4u);
  ASSERT_TRUE(live ? proc.playLivePreset(b) : proc.loadPreset(b));
  ASSERT_TRUE(pumpUntilActive(proc, b));
  EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
  // Let the preset parameter notification settle before comparing worker
  // revisions. The editor consumes its deferred bump after 400 ms.
  pumpMessages(500);
  const auto revision = proc.getCurrentChainRevision();
  const auto start = audio.blockCount();
  barrier->resume.signal();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!proc.loadingPoolIdleForTesting() && std::chrono::steady_clock::now() < deadline)
    pumpMessages();
  ASSERT_TRUE(proc.loadingPoolIdleForTesting());
  ASSERT_FALSE(barrier->timedOut.load());
  pumpMessages(100);
  const auto playing = audio.peaksFrom(start);
  ASSERT_FALSE(playing.empty());
  EXPECT_GT(*std::min_element(playing.begin(), playing.end()), 1e-4f);
  EXPECT_EQ(proc.getCurrentChainRevision(), revision) << "stale job touched the new block";
  EXPECT_EQ(activePresetId(proc), b);
  const auto block = proc.getChainState(-1)["chain"][0];
  EXPECT_TRUE(static_cast<bool>(block["loaded"]));
  EXPECT_FALSE(static_cast<bool>(block["loadFailed"]));
  EXPECT_FALSE(static_cast<bool>(block["modelLoading"]));
  EXPECT_EQ(static_cast<double>(block["params"]["slimSize"]), 1.0);
}

TEST(GaplessPresetTest, SettingsUndoKeepsThePlayingEngineDuringAModelSwitch) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto id = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto amp = proc.presetStoreForTransfer().load(id).getChildWithName("ChainSnapshot")
                       .getChildWithName("ChainBlocks").getChildWithProperty("id", "amp-A");
  const auto model = juce::JSON::parse(amp["toneJson"].toString())["models"][0];
  struct Barrier {
    juce::WaitableEvent reached, resume{true};
  };
  auto barrier = std::make_shared<Barrier>();
  proc.beforeModelFadeForTesting = [barrier] {
    barrier->reached.signal();
    barrier->resume.wait(10000);
  };
  const juce::ScopeGuard resume{[&] { barrier->resume.signal(); }};
  ASSERT_TRUE(proc.switchModel("amp-A", 100, model));
  ASSERT_TRUE(barrier->reached.wait(10000));
  ASSERT_TRUE(proc.setBlockParam("cab-A", "enabled", 0.0));
  for (const bool undo : {true, false}) {
    ASSERT_TRUE(undo ? proc.undoChain() : proc.redoChain());
    const auto block = proc.getChainState(-1)["chain"][0];
    EXPECT_TRUE(static_cast<bool>(block["loaded"]));
    EXPECT_TRUE(static_cast<bool>(block["modelLoading"]));
  }
  barrier->resume.signal();
  ASSERT_TRUE(waitForChainLoaded(proc));
}

void checkSupersededCapture(bool firstCapture) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  auto tone = juce::JSON::parse(makeIrBlockTree("cab", 2, 101)["toneJson"].toString());
  auto original = tone["models"][0];
  const auto initial = tmp.dir.getChildFile("original.wav");
  ASSERT_TRUE(testFile("cab-ir-test.wav").copyFileTo(initial));
  original.getDynamicObject()->setProperty("model_url", juce::URL(initial).toString(false));
  const auto source = tmp.dir.getChildFile("other.wav");
  ASSERT_TRUE(testFile("cab-ir-test-2.wav").copyFileTo(source));
  auto other = original.clone();
  other.getDynamicObject()->setProperty("id", 102);
  other.getDynamicObject()->setProperty("model_url", juce::URL(source).toString(false));

  std::string blockId;
  if (firstCapture) {
    tone.getDynamicObject()->setProperty("models", juce::Array<juce::var>{other});
  } else {
    blockId = proc.loadTone(juce::JSON::toString(tone));
    ASSERT_FALSE(blockId.empty());
    ASSERT_TRUE(waitForChainLoaded(proc));
  }

  struct Barrier {
    juce::WaitableEvent reached, resume{true};
  };
  auto barrier = std::make_shared<Barrier>();
  proc.beforeModelFadeForTesting = [barrier] {
    barrier->reached.signal();
    barrier->resume.wait(10000);
  };
  const juce::ScopeGuard resume{[&] { barrier->resume.signal(); }};
  const auto idle = [&] {
    for (int i = 0; i < 1000 && !proc.loadingPoolIdleForTesting(); ++i)
      juce::Thread::sleep(10);
    return proc.loadingPoolIdleForTesting();
  };
  if (firstCapture)
    blockId = proc.loadTone(juce::JSON::toString(tone));
  else
    ASSERT_TRUE(proc.switchModel(blockId, 102, other));
  ASSERT_FALSE(blockId.empty());
  ASSERT_TRUE(barrier->reached.wait(10000));
  ASSERT_TRUE(proc.switchModel(blockId, 101, original));
  barrier->resume.signal();
  ASSERT_TRUE(idle());
  EXPECT_EQ(static_cast<int>(proc.getChainState(-1)["chain"][0]["activeModelId"]), 101);
  ASSERT_TRUE(source.replaceWithText("unreadable as an IR"));
  ASSERT_TRUE(proc.switchModel(blockId, 102, other));
  ASSERT_TRUE(idle());
  const auto active = proc.getChainState(-1)["chain"][0];
  EXPECT_EQ(static_cast<int>(active["activeModelId"]), 102);
  EXPECT_TRUE(static_cast<bool>(active["loaded"]));
  EXPECT_FALSE(static_cast<bool>(active["loadFailed"]));
}

TEST(GaplessPresetTest, SupersededCaptureStaysCachedForTheSameTone) {
  checkSupersededCapture(false);
  checkSupersededCapture(true);
}

TEST(GaplessPresetTest, LiveSupersedesCachedLoadWithoutReopeningTheCue) {
  playOverPendingLoad(false);
}

TEST(GaplessPresetTest, LateFailureCannotFadeOrDisableAReusedBlockId) {
  playOverPendingLoad(true);
}

TEST(GaplessPresetTest, OrdinaryRecallAlsoRetiresTheOldRequest) {
  playOverPendingLoad(false, false);
}

TEST(GaplessPresetTest, LiveRejectsStaleVoicesAndBufferBeforeMuting) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto b = saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");

  ASSERT_TRUE(prepareLive(proc, a).wasOk());
  proc.setInputMode(TONE3000Processor::InputMode::DualMono);
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_FALSE(proc.playLivePreset(a));
  EXPECT_EQ(activePresetId(proc), b);
  EXPECT_FALSE(proc.isChainEditFadeHeld());

  // Growing the block invalidates the NAM capacity. Shrinking it below
  // the IR partition cap invalidates only the convolver.
  for (const int blockSize : {kBlock * 2, kBlock / 2}) {
    ASSERT_TRUE(prepareLive(proc, a).wasOk());
    proc.setPlayConfigDetails(2, 2, kFs, blockSize);
    proc.prepareToPlay(kFs, blockSize);
    EXPECT_FALSE(proc.playLivePreset(a));
    EXPECT_EQ(activePresetId(proc), b);
    EXPECT_FALSE(proc.isChainEditFadeHeld());
  }

  ASSERT_TRUE(prepareLive(proc, a).wasOk());
  ASSERT_TRUE(proc.playLivePreset(a));
  ASSERT_TRUE(pumpUntilActive(proc, a));
  EXPECT_EQ(proc.namEngineVoiceCount("amp-A"), 2);
  EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
}

TEST(GaplessPresetTest, LivePreflightRequiresDecodableEmbeddedModelsEvenForThePlayingRig) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  const auto a = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  const auto store = proc.presetStoreForTransfer();
  auto file = store.load(a);
  auto lane = file.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
  auto ir = lane.getChildWithProperty("type", "ir").getChildWithName("ModelCache").getChild(0);
  ASSERT_TRUE(ir.isValid());
  ir.setProperty("data", juce::var(juce::MemoryBlock("invalid", 7)), nullptr);
  const auto corrupt = store.save("Corrupt", file).id;
  ASSERT_TRUE(corrupt.isNotEmpty());
  EXPECT_TRUE(prepareLive(proc, corrupt).failed());
  EXPECT_FALSE(proc.playLivePreset(corrupt));
  auto amp = lane.getChildWithProperty("type", "nam");
  ASSERT_TRUE(amp.isValid());
  amp.removeChild(amp.getChildWithName("ModelCache"), nullptr);
  const auto missing = store.save("Missing", file).id;
  ASSERT_TRUE(missing.isNotEmpty());
  EXPECT_TRUE(prepareLive(proc, missing).failed());
  EXPECT_FALSE(proc.playLivePreset(missing));
  EXPECT_TRUE(prepareLive(proc, "deleted").failed());
  EXPECT_EQ(activePresetId(proc), a);
  EXPECT_TRUE(waitForChainLoaded(proc));
}

}  // namespace
