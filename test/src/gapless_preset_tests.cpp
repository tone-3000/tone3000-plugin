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
#include "SwitchRamp.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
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
  explicit AudioRunner(TONE3000Processor& p, bool captureSignal = false, bool dc = false)
      : capture(captureSignal), proc(p) {
    if (capture)
      signal.reserve(1024);
    // 250 Hz = 192 samples per cycle; 3 blocks of 256 = 4 whole cycles.
    sine = dc ? std::vector<float>(3 * kBlock, 0.1f) : makeSine(3 * kBlock, 250.0, 0.25f);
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
      const bool held = capture && proc.isChainEditFadeHeld();
      proc.processBlock(buffer, midi);
      const float peak = buffer.getMagnitude(0, 0, kBlock);
      {
        std::lock_guard<std::mutex> lock(mutex);
        peaks.push_back(peak);
        if (capture) {
          auto& block = signal.emplace_back();
          block.held = held || proc.isChainEditFadeHeld();
          for (int i = 0; i < kBlock; ++i) {
            const float l = std::abs(buffer.getSample(0, i));
            const float r = std::abs(buffer.getSample(1, i));
            block.finite &= std::isfinite(l) && std::isfinite(r);
            block.levels[static_cast<size_t>(i)] = std::min(l, r);
          }
        }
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

  bool waitForBlocks(size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (blockCount() < count) {
      if (std::chrono::steady_clock::now() >= deadline)
        return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  struct SignalBlock {
    std::array<float, kBlock> levels;
    bool held;
    bool finite = true;
  };
  std::vector<SignalBlock> signalFrom(size_t first) {
    std::lock_guard<std::mutex> lock(mutex);
    return {signal.begin() + static_cast<std::ptrdiff_t>(first), signal.end()};
  }

  const bool capture;
  std::vector<SignalBlock> signal;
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

TEST(GaplessPresetTest, StagedAmpAndCabReachSavedLevelsWithoutASecondFade) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);

  // Within a pair even the block, tone and model IDs match. Only the tier changes.
  struct Rig {
    juce::String id;
    const char* name;
    int ampModel;
    double size;
  };
  const Rig a{saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav"),
              "aLite", 100, 0.0};
  ASSERT_TRUE(proc.setBlockSlimSize("amp-A", 1.0));
  const Rig aFull{proc.savePreset("A Full")["id"].toString(), "aFull", 100, 1.0};
  const Rig b{saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav"),
              "bLite", 300, 0.0};
  ASSERT_TRUE(proc.setBlockSlimSize("amp-B", 1.0));
  const Rig bFull{proc.savePreset("B Full")["id"].toString(), "bFull", 300, 1.0};

  ASSERT_TRUE(proc.loadPreset(a.id));
  ASSERT_TRUE(waitForChainLoaded(proc));
  const int latency = proc.getLatencySamples();
  AudioRunner audio(proc, true);
  ASSERT_TRUE(audio.waitForBlocks(132));  // ~700 ms to settle the initial rig
  auto steadyPeak = [&] {
    const auto tail = audio.peaksFrom(audio.blockCount() - 20);
    return *std::min_element(tail.begin(), tail.end());
  };
  float before = steadyPeak();
  ASSERT_GT(before, 1e-3f);
  std::map<std::string, float> settled{{a.name, before}};
  Rig current = a;
  for (const Rig& next : {aFull, a, b, a, bFull, aFull, bFull, a}) {
    const std::string step = std::string(current.name) + "_to_" + next.name;
    SCOPED_TRACE(step);
    ASSERT_EQ(activePresetId(proc), current.id);
    ASSERT_NE(current.id, next.id);
    const auto first = audio.blockCount();
    const auto start = std::chrono::steady_clock::now();
    ASSERT_TRUE(proc.loadPreset(next.id));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto callUs = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();

    // The old rig must keep playing until the staged engines arrive.
    // On Core a same-model size change can apply synchronously.
    const bool staged = activePresetId(proc) == current.id;
    if (current.ampModel != next.ampModel)
      EXPECT_TRUE(staged);
    if (staged) {
      ASSERT_TRUE(audio.waitForBlocks(audio.blockCount() + 2));
      EXPECT_FALSE(proc.isChainEditFadeHeld());
      EXPECT_EQ(activePresetId(proc), current.id);
    }
    ASSERT_TRUE(pumpUntilActive(proc, next.id)) << logTail();
    const auto mute = proc.getLastChainEditMute();
    // Let the cab impulse and the model history settle before comparing the
    // level with earlier visits to this preset via a different switch path.
    ASSERT_TRUE(audio.waitForBlocks(audio.blockCount() + 120));
    const float after = steadyPeak();
    ASSERT_GT(after, 1e-4f);
    const auto [reference, firstVisit] = settled.emplace(next.name, after);
    if (!firstVisit)
      EXPECT_NEAR(after, reference->second, reference->second * 0.01f);
    EXPECT_EQ(proc.getLatencySamples(), latency);
    const auto state = proc.getChainState(-1);
    const auto* chain = state["chain"].getArray();
    ASSERT_NE(chain, nullptr);
    int tones = 0;
    for (const auto& block : *chain) {
      if (block["kind"].toString() != "tone")
        continue;
      EXPECT_TRUE(static_cast<bool>(block["loaded"]));
      EXPECT_FALSE(static_cast<bool>(block["modelLoading"]));
      EXPECT_TRUE(static_cast<bool>(block["params"]["enabled"]));
      EXPECT_EQ(static_cast<int>(block["activeModelId"]), next.ampModel + tones);
      if (tones == 0) {
        ASSERT_TRUE(block["params"].hasProperty("slimSize"));
        EXPECT_EQ(static_cast<double>(block["params"]["slimSize"]), next.size);
      }
      ++tones;
    }
    EXPECT_EQ(tones, 2);

    // Measure both sides of the splice at sample resolution. A callback
    // straddling a fade change belongs to the splice. Everywhere else a
    // whole missing callback is a dropout, even across a block boundary.
    const float floor = 0.05f * std::min(before, after);
    size_t quiet = 0, longest = 0, outside = 0, longestOutside = 0;
    size_t silent = 0, longestSilent = 0;
    for (const auto& block : audio.signalFrom(first)) {
      ASSERT_TRUE(block.finite);
      for (float level : block.levels) {
        silent = level == 0.0f ? silent + 1 : 0;
        longestSilent = std::max(longestSilent, silent);
        quiet = level < floor ? quiet + 1 : 0;
        outside = !block.held && level < floor ? outside + 1 : 0;
        longest = std::max(longest, quiet);
        longestOutside = std::max(longestOutside, outside);
      }
    }
    const double quietMs = 1000.0 * static_cast<double>(longest) / kFs;
    std::printf("  %s staged=%d call=%lld us mute=%d ms reload=%d quiet=%zu frames (%.4f ms) "
                "outside=%zu frames zero=%zu frames peaks=%.6f/%.6f\n",
                step.c_str(), static_cast<int>(staged), static_cast<long long>(callUs), mute.ms,
                static_cast<int>(mute.waitedOnLoads), longest, quietMs, longestOutside,
                longestSilent, before, after);
    RecordProperty(step + "_staged", static_cast<int>(staged));
    RecordProperty(step + "_reload", static_cast<int>(mute.waitedOnLoads));
    RecordProperty(step + "_callUs", std::to_string(callUs));
    RecordProperty(step + "_muteMs", mute.ms);
    RecordProperty(step + "_quietFrames", std::to_string(longest));
    RecordProperty(step + "_outsideFrames", std::to_string(longestOutside));
    EXPECT_GE(mute.ms, 0);
    EXPECT_FALSE(mute.waitedOnLoads) << logTail();
    EXPECT_LT(longestOutside, static_cast<size_t>(kBlock));
    EXPECT_LT(longestSilent, static_cast<size_t>(kBlock * 10));
    // A cached reload adds a 60 ms grace period. A ready splice must stay
    // below that even if the reload finished before the loader's first scan.
    EXPECT_LT(quietMs, 60.0);
    before = after;
    current = next;
  }
}

TEST(GaplessPresetTest, RapidRetriggerKeepsPartialGainAcrossALargerCallback) {
  juce::LinearSmoothedValue<float> gain(0.0f);
  const float seconds = static_cast<float>(kSwitchFadeSeconds);
  juce::AudioBuffer<float> buffer(2, 64);
  for (int ch = 0; ch < 2; ++ch)
    std::fill_n(buffer.getWritePointer(ch), 64, 1.0f);
  ASSERT_FALSE(t3k::applySwitchRamp(buffer, gain, kFs, seconds, false));
  const float partial = gain.getCurrentValue();
  ASSERT_GT(partial, 0.0f);
  ASSERT_LT(partial, 0.3f);
  buffer.setSize(2, 512);
  for (int ch = 0; ch < 2; ++ch)
    std::fill_n(buffer.getWritePointer(ch), 512, 1.0f);
  ASSERT_TRUE(t3k::applySwitchRamp(buffer, gain, kFs, seconds, true));
  for (int ch = 0; ch < 2; ++ch) {
    EXPECT_FLOAT_EQ(buffer.getSample(ch, 0), partial);
    EXPECT_FLOAT_EQ(buffer.getMagnitude(ch, 0, 512), partial);
    EXPECT_FLOAT_EQ(buffer.getSample(ch, 511), 0.0f);
    EXPECT_GT(buffer.getSample(ch, 510), 0.0f);
  }
}

// A retained block and the image mixer already have their own glides.
// They must not carry the old, louder setting past the global splice.
TEST(GaplessPresetTest, RecallDoesNotExposeBypassOldBalanceOrAnAmplifiedEqTail) {
  for (const juce::String scenario : {"bypass", "stereo", "merged", "eq", "align", "pitch", "tail", "pre"}) {
    SCOPED_TRACE(scenario.toStdString());
    TempPresetDir tmp;
    ChainTestProcessor proc;
    proc.setPresetStoreForTesting(tmp.dir);
    proc.setPlayConfigDetails(2, 2, kFs, kBlock);
    proc.prepareToPlay(kFs, kBlock);
    const bool eq = scenario == "eq";
    const bool pitch = scenario == "pitch";
    const bool bypass = scenario == "bypass";
    auto set = [&](const char* id, float value) {
      proc.parameters.getParameter(id)->setValueNotifyingHost(value);
    };
    auto recall = [&](bool incoming) {
      juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks"), right("RightChainBlocks");
      const bool pre = scenario == "pre";
      rig.setProperty("stereoEnabled", !eq && !bypass && !pitch && !pre, nullptr);
      if (pre)
        rig.setProperty("spreadPre", true, nullptr);
      if (!eq) {
        auto cab = makeIrBlockTree("cab", 1, 100);
        cab.setProperty("enabled", !bypass || incoming, nullptr);
        cab.setProperty("mix", 0.0, nullptr);
        cab.setProperty("outputGain", bypass ? 0.0 : (pre && incoming ? 1.0 : 0.5), nullptr);
        left.appendChild(cab, nullptr);
      }
      rig.appendChild(left, nullptr);
      rig.appendChild(right, nullptr);
      if (scenario == "merged" || scenario == "tail") {
        auto tail = makeIrBlockTree("tail", 2, 200);
        tail.setProperty("mix", 0.0, nullptr);
        if (scenario == "tail")
          tail.setProperty("outputGain", incoming ? 1.0 : 0.5, nullptr);
        juce::ValueTree lane("TailChainBlocks");
        lane.appendChild(tail, nullptr);
        rig.appendChild(lane, nullptr);
        rig.setProperty("mergeSide", "left", nullptr);
        rig.setProperty("merged", true, nullptr);
      }
      proc.restoreFromTree(rig);
      EXPECT_TRUE(waitForChainLoaded(proc));
      set("gateEnabled", 0.0f);
      if (eq) {
        set("toneEqEnabled", 1.0f);
        set("toneBass", 1.0f);
        set("inputLevel", incoming ? 0.0f : 0.5f);
        set("outputLevel", incoming ? 0.75f : 0.0f);
      } else if (pre) {
        set("spreadEnabled", 1.0f);
        set("spreadWobbleEnabled", 0.0f);
        set("spreadOffset", 1.0f);
        set("inputLevel", incoming ? 0.0f : 0.5f);
      } else if (scenario == "align" || pitch || scenario == "tail") {
        set(pitch ? "pitchEnabled" : "alignEnabled", 1.0f);
        set("alignOffset", 0.0f);
        set("inputLevel", incoming ? 0.0f : 0.5f);
        set("outputLevel", incoming && scenario != "tail" ? 1.0f : 0.5f);
      } else if (!bypass) {
        set("outputBalance", incoming ? 1.0f : 0.0f);
      }
    };
    recall(true);
    const auto target = proc.savePreset("Target")["id"].toString();
    ASSERT_TRUE(target.isNotEmpty());
    recall(false);
    AudioRunner audio(proc, true);
    ASSERT_TRUE(audio.waitForBlocks(100));
    const auto begin = audio.blockCount();
    ASSERT_TRUE(proc.loadPreset(target));
    ASSERT_TRUE(pumpUntilActive(proc, target));
    ASSERT_TRUE(audio.waitForBlocks(begin + 120));
    const auto trace = audio.signalFrom(begin);
    const auto peaks = audio.peaksFrom(begin);
    const float steady = *std::max_element(peaks.end() - 12, peaks.end());
    ASSERT_GT(steady, 1e-5f);
    const auto held = std::find_if(trace.rbegin(), trace.rend(), [](const auto& b) { return b.held; });
    ASSERT_NE(held, trace.rend());
    const auto first = std::distance(trace.begin(), held.base());
    ASSERT_GE(peaks.size(), first + 12);
    const float peak = *std::max_element(peaks.begin() + first, peaks.begin() + first + 12);
    EXPECT_LT(peak, steady * 1.3f) << "Incoming steady peak " << steady;
    EXPECT_GT(peak, steady * 0.90f);
  }
}

TEST(GaplessPresetTest, ReusedWetReverbKeepsItsTailOnlyAtSafeLevels) {
  for (const juce::String scenario :
       {"unchanged", "master", "block", "disabled", "downstream", "upstream", "slow host"}) {
    SCOPED_TRACE(scenario.toStdString());
    TempPresetDir tmp;
    ChainTestProcessor proc;
    proc.setPresetStoreForTesting(tmp.dir);
    proc.setPlayConfigDetails(2, 2, kFs, kBlock);
    proc.setNonRealtime(true);
    proc.prepareToPlay(kFs, kBlock);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    // At zero mix only the outer blocks' post-mix trims affect the signal.
    auto before = makeIrBlockTree("before", 2, 200);
    auto after = makeIrBlockTree("after", 3, 300);
    before.setProperty("mix", 0.0f, nullptr);
    after.setProperty("mix", 0.0f, nullptr);
    left.appendChild(before, nullptr);
    left.appendChild(makeIrBlockTree("room", 1, 100, "reverb-ir-mono-test.wav", "space"), nullptr);
    left.appendChild(after, nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    ASSERT_TRUE(waitForChainLoaded(proc));
    proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
    const auto setGains = [&](float in, float out) {
      if (scenario == "master") {
        proc.parameters.getParameter("inputLevel")->setValueNotifyingHost(in);
        proc.parameters.getParameter("outputLevel")->setValueNotifyingHost(out);
      } else if (scenario == "disabled") {
        EXPECT_TRUE(proc.setBlockParam("room", "enabled", out == 1.0f ? 0.0f : 1.0f));
        EXPECT_TRUE(proc.setBlockParam("room", "outputGain", out));
      } else if (scenario == "block") {
        EXPECT_TRUE(proc.setBlockParam("room", "inputGain", in));
        EXPECT_TRUE(proc.setBlockParam("room", "outputGain", out));
      } else if (scenario == "downstream" || scenario == "slow host") {
        EXPECT_TRUE(proc.setBlockParam("before", "outputGain", in));
        EXPECT_TRUE(proc.setBlockParam("after", "outputGain", out));
      } else if (scenario == "upstream") {
        EXPECT_TRUE(proc.setBlockParam("before", "outputGain", out));
      }
    };
    setGains(0.0f, 1.0f);  // -24 dB in, +24 dB out
    const auto target = proc.savePreset("Return")["id"].toString();
    ASSERT_TRUE(target.isNotEmpty());
    setGains(0.5f, 0.5f);
    auto* input = proc.parameters.getParameter("inputLevel");
    if (scenario == "slow host")
      input->setValueNotifyingHost(0.49f);  // Ensure a notification without a master cut.
    std::vector<float> excitation(32 * kBlock, 0.0f);
    excitation.back() = 0.5f;
    processStereo(proc, excitation, kBlock);
    letAudioGoIdle();  // Keep the entire impulse response across the splice.
    struct DuringRecall : juce::AudioProcessorParameter::Listener {
      explicit DuringRecall(TONE3000Processor& p) : processor(p) {}
      void parameterGestureChanged(int, bool) override {}
      void parameterValueChanged(int, float) override {
        called = true;
        // More than 50 ms of muted callbacks would finish a knob glide.
        processStereo(processor, std::vector<float>(12 * kBlock, 0.0f), kBlock);
      }
      TONE3000Processor& processor;
      bool called = false;
    } listener(proc);
    if (scenario == "slow host")
      input->addListener(&listener);
    const bool loaded = proc.loadPreset(target);
    if (scenario == "slow host") {
      input->removeListener(&listener);
      EXPECT_TRUE(listener.called);
    }
    ASSERT_TRUE(loaded);
    ASSERT_TRUE(waitForChainLoaded(proc));
    if (scenario == "disabled")
      ASSERT_TRUE(proc.setBlockParam("room", "enabled", 1.0f));
    const auto tail = processStereo(proc, std::vector<float>(96 * kBlock, 0.0f), kBlock).first;
    float peak = 0.0f;
    // Measure the late reverb after the switch ramp and DC transient.
    for (size_t i = 32 * kBlock; i < tail.size(); ++i)
      peak = std::max(peak, std::abs(tail[i]));
    if (scenario == "unchanged" || scenario == "upstream")
      EXPECT_GT(peak, 1e-4f);
    else
      EXPECT_LT(peak, 1e-4f);
  }
}

TEST(GaplessPresetTest, SameRigKeepsTheDcBlockerSettled) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  auto* input = proc.parameters.getParameter("inputLevel");
  input->setValueNotifyingHost(0.0f);
  const auto quiet = proc.savePreset("Reduced input")["id"].toString();
  input->setValueNotifyingHost(0.499f);
  const auto trim = proc.savePreset("Minor trim")["id"].toString();
  ASSERT_TRUE(trim.isNotEmpty());
  ASSERT_TRUE(quiet.isNotEmpty());
  input->setValueNotifyingHost(0.5f);
  const auto id = proc.savePreset("DC")["id"].toString();
  ASSERT_TRUE(id.isNotEmpty());
  AudioRunner audio(proc, false, true);
  ASSERT_TRUE(audio.waitForBlocks(130));
  const auto begin = audio.blockCount();
  ASSERT_TRUE(proc.loadPreset(id));
  ASSERT_TRUE(pumpUntilActive(proc, id));
  ASSERT_TRUE(audio.waitForBlocks(begin + 30));
  const auto peaks = audio.peaksFrom(begin - 2);
  EXPECT_LT(*std::max_element(peaks.begin(), peaks.end()), 1e-4f);

  const auto minor = audio.blockCount();
  ASSERT_TRUE(proc.loadPreset(trim));
  ASSERT_TRUE(pumpUntilActive(proc, trim));
  ASSERT_TRUE(audio.waitForBlocks(minor + 30));
  const auto trimmed = audio.peaksFrom(minor);
  ASSERT_FALSE(trimmed.empty());
  EXPECT_LT(*std::max_element(trimmed.begin(), trimmed.end()), 0.001f);

  const auto cut = audio.blockCount();
  ASSERT_TRUE(proc.loadPreset(quiet));
  ASSERT_TRUE(pumpUntilActive(proc, quiet));
  ASSERT_TRUE(audio.waitForBlocks(cut + 30));
  const auto reduced = audio.peaksFrom(cut);
  ASSERT_FALSE(reduced.empty());
  EXPECT_LT(*std::max_element(reduced.begin(), reduced.end()), 0.007f);
}

TEST(GaplessPresetTest, QuietRigStartsAtItsSavedMasterAndNormalization) {
  TempPresetDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  auto* output = proc.parameters.getParameter("outputLevel");
  auto* loudness = proc.parameters.getParameter("targetLoudness");
  ASSERT_NE(output, nullptr);
  ASSERT_NE(loudness, nullptr);
  loudness->setValueNotifyingHost(loudness->convertTo0to1(-42.0f));
  output->setValueNotifyingHost(0.1f);
  const auto quiet = saveRigAsPreset(proc, "A", 1, "a2-amp-test.nam", "cab-ir-test.wav");
  output->setValueNotifyingHost(0.9f);
  saveRigAsPreset(proc, "B", 3, "a2-am-test-2.nam", "cab-ir-test-2.wav");
  AudioRunner audio(proc, true);
  ASSERT_TRUE(audio.waitForBlocks(120));
  ASSERT_TRUE(proc.loadPreset(quiet));
  ASSERT_TRUE(pumpUntilActive(proc, quiet));
  const auto start = audio.blockCount();
  ASSERT_TRUE(audio.waitForBlocks(start + 120));
  const auto peaks = audio.peaksFrom(start);
  const float steady = *std::max_element(peaks.end() - 12, peaks.end());
  const float initial = *std::max_element(peaks.begin(), peaks.begin() + 16);
  ASSERT_GT(steady, 1e-6f);
  EXPECT_GT(initial, 0.8f * steady);
  EXPECT_LT(initial, 1.25f * steady);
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

}  // namespace
