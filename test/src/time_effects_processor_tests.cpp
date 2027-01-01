// Exercise the real chain, including the host-rate boundary, rather than a
// second copy of the effects' DSP. All model bytes come from the test assets.
#include "chain_test_helpers.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

void prepare(ChainTestProcessor& proc, int block = 512, int channels = 2, int rate = 48000) {
  proc.setPlayConfigDetails(channels, channels, rate, block);
  proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  proc.prepareToPlay(rate, block);
}

std::string delay(ChainTestProcessor& proc, int ms, const std::string& slot = {}) {
  const auto id = proc.addEffect(ChainEffect::delay, slot);
  EXPECT_FALSE(id.empty());
  EXPECT_TRUE(proc.setBlockParam(id, "fxTime", ms));
  EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0));
  EXPECT_TRUE(proc.setBlockParam(id, "mix", 1));
  return id;
}

// Park the flanger's tap at its 3 ms centre so the arrival is deterministic.
std::string fixedFlanger(ChainTestProcessor& proc, const std::string& slot = {}) {
  const auto id = proc.addEffect(ChainEffect::flanger, slot);
  EXPECT_FALSE(id.empty());
  EXPECT_TRUE(proc.setBlockParam(id, "fxDepth", 0));
  EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0));
  EXPECT_TRUE(proc.setBlockParam(id, "mix", 1));
  return id;
}

// Include real empty-slot ids: reorderChainBlocks takes a whole lane.
LaneIds slots(const ChainTestProcessor& proc, const char* lane = "chain") {
  LaneIds result;
  const auto state = proc.getChainState(-1);
  if (const auto* items = state[lane].getArray())
    for (const auto& item : *items)
      result.push_back(item["blockId"].toString().toStdString());
  return result;
}

TEST(TimeEffectsProcessorTest, MovingDelayAcrossAnAmpChangesWhatDrivesTheModel) {
  constexpr int lag = 2400;  // 50 ms
  const auto mixEcho = [](const std::vector<float>& audio) {
    std::vector<float> out(audio.size());
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = 0.5f * (audio[i] + (i < lag ? 0.0f : audio[i - lag]));
    return out;
  };
  // Half-wet is deliberate: a pure time shift would commute with an amp.
  // Predict each order using a bare amp and an offline two-tap mix.
  auto input = makeNoise(16384, 73, 0.15f);
  input.insert(input.begin(), 12288, 0.0f);  // settle the edit and power fades
  const auto loadAmp = [](ChainTestProcessor& proc) {
    prepare(proc);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    left.appendChild(makeNamBlockTree("amp", 1, 101), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    ASSERT_TRUE(waitForChainLoaded(proc));
  };
  const auto ampOnly = [&](const std::vector<float>& in) {
    ChainTestProcessor proc;
    loadAmp(proc);
    return processStereo(proc, in).first;
  };
  const auto before = ampOnly(mixEcho(input));
  const auto after = mixEcho(ampOnly(input));
  constexpr size_t settled = 16384;
  ASSERT_GT(settledMaxChannelDiff(before, after, settled), 0.005f);

  ChainTestProcessor proc;
  loadAmp(proc);
  const auto id = delay(proc, 50);
  ASSERT_TRUE(proc.setBlockParam(id, "mix", 0.5));
  auto order = slots(proc);
  ASSERT_GE(order.size(), 2u);
  ASSERT_EQ(order[0], "amp");
  ASSERT_EQ(order[1], id);
  const auto post = processStereo(proc, input).first;
  EXPECT_LT(settledMaxChannelDiff(post, after, settled), 0.0005f);

  letAudioGoIdle();
  std::swap(order[0], order[1]);
  ASSERT_TRUE(proc.reorderChainBlocks(order));
  const auto pre = processStereo(proc, input).first;
  EXPECT_LT(settledMaxChannelDiff(pre, before, settled), 0.0005f);
}

TEST(TimeEffectsProcessorTest, StereoBounceFeedsBothRepeatsToASingleAmpVoice) {
  const auto render = [](bool beforeAmp, double bounce) {
    ChainTestProcessor proc;
    prepare(proc, 128);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    left.appendChild(makeNamBlockTree("amp", 1, 101), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    EXPECT_TRUE(waitForChainLoaded(proc));
    const auto id = delay(proc, 50);
    EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0.5));
    EXPECT_TRUE(proc.setBlockParam(id, "fxPingPong", bounce));
    if (beforeAmp) {
      auto order = slots(proc);
      std::swap(order.at(0), order.at(1));
      EXPECT_TRUE(proc.reorderChainBlocks(order));
    }
    EXPECT_EQ(static_cast<bool>(proc.getChainState(-1)["stereoIrActive"]), !beforeAmp && bounce > 0);
    if (beforeAmp && bounce > 0) {
      EXPECT_TRUE(proc.setBlockParam("amp", "mix", 0.5));
      EXPECT_TRUE(static_cast<bool>(proc.getChainState(-1)["stereoIrActive"]));
      EXPECT_TRUE(proc.setBlockParam("amp", "mix", 1));
    }
    std::vector<float> phrase(32768);
    const auto attack = makeSine(960, 440.0, 0.25f);
    std::copy(attack.begin(), attack.end(), phrase.begin() + 8192);
    return processStereo(proc, phrase, 128);
  };
  const auto plain = render(true, 0);
  const auto bounced = render(true, 1);
  const auto wide = render(false, 1);
  EXPECT_LT(settledMaxChannelDiff(bounced.first, plain.first, 8192), 1.0e-5f);
  EXPECT_LT(settledMaxChannelDiff(bounced.second, plain.second, 8192), 1.0e-5f);
  EXPECT_GT(settledMaxChannelDiff(wide.first, wide.second, 8192), 0.01f);
}

TEST(TimeEffectsProcessorTest, OutputMeterFollowsTheWetStereoReturn) {
  ChainTestProcessor proc;
  prepare(proc);
  const auto stereoMeter = [&] { return static_cast<bool>(proc.getChainState(-1)["stereoIrActive"]); };
  const auto room = proc.addEffect(ChainEffect::reverb);
  ASSERT_FALSE(room.empty());
  EXPECT_TRUE(stereoMeter());
  ASSERT_TRUE(proc.setBlockParam(room, "fxWidth", 0));
  EXPECT_FALSE(stereoMeter());
  ASSERT_TRUE(proc.setBlockParam(room, "fxWidth", 1));
  ASSERT_TRUE(proc.setBlockParam(room, "mix", 0));
  EXPECT_FALSE(stereoMeter());
  ASSERT_TRUE(proc.setBlockParam(room, "mix", 0.25));
  ASSERT_TRUE(proc.setBlockParam(room, "enabled", 0));
  EXPECT_FALSE(stereoMeter());
  ASSERT_FALSE(proc.addEffect(ChainEffect::whammy).empty());
  EXPECT_FALSE(stereoMeter());
  ASSERT_FALSE(proc.addEffect(ChainEffect::rotary).empty());
  EXPECT_TRUE(stereoMeter());
  const auto monoRoom = proc.addEffect(ChainEffect::reverb);
  ASSERT_TRUE(proc.setBlockParam(monoRoom, "fxWidth", 0));
  ASSERT_TRUE(proc.setBlockParam(monoRoom, "mix", 1));
  EXPECT_FALSE(stereoMeter());
  ASSERT_TRUE(proc.setBlockParam(monoRoom, "mix", 0.5));
  EXPECT_TRUE(stereoMeter());  // The dry path still carries Rotary.
  proc.setInputMode(TONE3000Processor::InputMode::DualMono);
  EXPECT_FALSE(stereoMeter());  // Dual Mono already has two meters.
  proc.setInputMode(TONE3000Processor::InputMode::Stereo);
  prepare(proc, 512, 1);
  EXPECT_FALSE(stereoMeter());
}

TEST(TimeEffectsProcessorTest, RepeatedPrepareStartsThePitchTrackerAtTheSameResamplerPhase) {
  ChainTestProcessor proc;
  prepare(proc, 64, 2, 44100);
  ASSERT_FALSE(proc.addEffect(ChainEffect::octaver).empty());

  // A non-integral number of 48 kHz frames elapses between starts. Reusing
  // that fractional position changes the waveform the pitch tracker sees.
  auto input = makeNoise(16384, 23, 0.25f);
  input.insert(input.begin(), 8192, 0.0f);
  for (const int rate : {44100, 96000}) {
    SCOPED_TRACE(rate);
    const auto render = [&](int block) {
      proc.releaseResources();
      prepare(proc, block, 2, rate);
      return processStereo(proc, input, block).first;
    };
    const auto first = render(64);
    ASSERT_GT(settledMaxChannelDiff(first, std::vector<float>(first.size()), 0), 0.01f);
    EXPECT_EQ(first, render(64));
    // The host can advertise a shorter block than the boundary's prefill.
    const auto shortBlocks = render(16);
    EXPECT_EQ(shortBlocks, render(16));
    EXPECT_LT(settledMaxChannelDiff(first, shortBlocks, 0), 1.0e-5f);
  }
}

TEST(TimeEffectsProcessorTest, FirstNoteAfterRestoreSurvivesTheHostNotification) {
  ChainTestProcessor source;
  prepare(source, 64);
  delay(source, 50);
  juce::MemoryBlock state;
  source.getStateInformation(state);

  // The host can render the first block as soon as the program notification
  // arrives. Model that interleaving without sleeps or a racing test thread.
  struct Host final : juce::AudioProcessorListener {
    bool played = false;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor* processor,
                               const juce::AudioProcessorListener::ChangeDetails& details) override {
      if (!details.programChanged || played)
        return;
      auto& player = *static_cast<ChainTestProcessor*>(processor);
      if (player.isChainEditFadeHeld())
        return;
      played = true;
      // Let the wet fade settle while the notification is still in flight.
      processStereo(player, std::vector<float>(4096), 64);
      std::vector<float> note(64);
      note.front() = 0.5f;
      processStereo(player, note, 64);
    }
  } host;

  ChainTestProcessor player;
  prepare(player, 64);
  player.addListener(&host);
  player.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  player.removeListener(&host);
  ASSERT_TRUE(host.played);
  const auto tail = processStereo(player, std::vector<float>(4096), 64).first;
  EXPECT_NEAR(tail[50 * 48 - 64], 0.5f, 0.001f);
}

TEST(TimeEffectsProcessorTest, EffectOnlyStateStartsOnTheFirstCallbackWithoutWaitingForAWorker) {
  ChainTestProcessor source;
  prepare(source, 64);
  ASSERT_FALSE(source.addEffect(ChainEffect::tremolo).empty());
  juce::MemoryBlock state;
  source.getStateInformation(state);

  const auto input = makeNoise(16384, 83, 0.2f);
  const auto restore = [&] {
    ChainTestProcessor player;
    player.setPlayConfigDetails(2, 2, 48000, 64);
    player.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    EXPECT_FALSE(player.isChainEditFadeHeld());
    player.prepareToPlay(48000, 64);
    return processStereo(player, input, 64).first;
  };
  const auto first = restore();
  EXPECT_GT(settledMaxChannelDiff(first, std::vector<float>(first.size()), 0), 0.01f);
  EXPECT_EQ(first, restore());
}

TEST(TimeEffectsProcessorTest, UnisonPedalCannotCollapseAnAlreadyWideSpreadPre) {
  const auto render = [](bool raiseMix) {
    constexpr int frames = 128;
    ChainTestProcessor proc;
    prepare(proc, frames);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    rig.setProperty("spreadPre", true, nullptr);
    left.appendChild(makeNamBlockTree("amp", 1, 101), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    EXPECT_TRUE(waitForChainLoaded(proc));
    const auto id = proc.addEffect(ChainEffect::whammy);
    EXPECT_TRUE(proc.setBlockParam(id, "mix", 0.0));
    auto order = slots(proc);
    std::swap(order.at(0), order.at(1));
    EXPECT_TRUE(proc.reorderChainBlocks(order));
    proc.prepareToPlay(48000, frames);
    proc.parameters.getParameter("spreadWobbleEnabled")->setValueNotifyingHost(0);
    proc.parameters.getParameter("spreadOffset")->setValueNotifyingHost(1);
    proc.parameters.getParameter("spreadEnabled")->setValueNotifyingHost(1);
    processStereo(proc, makeNoise(49152, 721, 0.2f), frames);
    if (raiseMix)
      EXPECT_TRUE(proc.setBlockParam(id, "mix", 0.001));
    return processStereo(proc, makeNoise(4096, 456, 0.2f), frames);
  };
  const auto control = render(false);
  const auto raised = render(true);
  EXPECT_GT(settledMaxChannelDiff(control.first, control.second, 0), 0.01f);
  EXPECT_LT(settledMaxChannelDiff(control.first, raised.first, 0), 1.0e-5f);
  EXPECT_LT(settledMaxChannelDiff(control.second, raised.second, 0), 1.0e-5f);
}

TEST(TimeEffectsProcessorTest, RightEchoReachesTheAmpWhileSpreadPreWarmsUp) {
  constexpr int start = 16384, frames = 128;
  const auto render = [](bool engage) {
    ChainTestProcessor proc;
    prepare(proc, frames);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    rig.setProperty("spreadPre", true, nullptr);
    left.appendChild(makeNamBlockTree("amp", 1, 101), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    EXPECT_TRUE(waitForChainLoaded(proc));
    const auto id = delay(proc, 50);
    EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0.6));
    EXPECT_TRUE(proc.setBlockParam(id, "fxPingPong", 1));
    auto order = slots(proc);
    std::swap(order.at(0), order.at(1));
    EXPECT_TRUE(proc.reorderChainBlocks(order));
    proc.prepareToPlay(48000, frames);
    auto* power = proc.parameters.getParameter("spreadEnabled");
    power->setValueNotifyingHost(0);
    // The second tap starts exactly on the first warm-up callback.
    std::vector<float> phrase(start);
    const auto note = makeSine(960, 440.0, 0.2f);
    std::copy(note.begin(), note.end(), phrase.begin() + start - 4800);
    processStereo(proc, phrase, frames);
    if (engage)
      power->setValueNotifyingHost(1);
    return processStereo(proc, std::vector<float>(frames), frames).first;
  };
  const auto control = render(false);
  EXPECT_GT(*std::max_element(control.begin(), control.end()), 1.0e-3f);
  EXPECT_LT(settledMaxChannelDiff(control, render(true), 0), 1.0e-5f);
}

TEST(TimeEffectsProcessorTest, MonoDeviceAndPostSpreadKeepBothSidesOfBounce) {
  const auto render = [](bool spread, double bounce) {
    ChainTestProcessor proc;
    proc.setPlayConfigDetails(2, spread ? 2 : 1, 48000, 128);
    proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0);
    proc.parameters.getParameter("spreadEnabled")->setValueNotifyingHost(spread ? 1.0f : 0.0f);
    proc.parameters.getParameter("spreadOffset")->setValueNotifyingHost(0.5f);
    proc.prepareToPlay(48000, 128);
    const auto id = delay(proc, 50);
    EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0.6));
    EXPECT_TRUE(proc.setBlockParam(id, "fxPingPong", bounce));
    std::vector<float> phrase(32768);
    phrase[8192] = 0.25f;
    return processStereo(proc, phrase, 128).first;
  };
  for (const bool spread : {false, true}) {
    const auto plain = render(spread, 0);
    const auto bounced = render(spread, 1);
    EXPECT_GT(*std::max_element(plain.begin(), plain.end()), 0.1f);
    EXPECT_LT(settledMaxChannelDiff(bounced, plain, 8192), 1.0e-5f);
  }
}

TEST(TimeEffectsProcessorTest, DelayTimeTracksTheHostClockWithoutAddingPluginLatency) {
  constexpr int block = 127;
  for (const int rate : {44100, 48000, 96000}) {
    for (const int channels : {1, 2}) {
      for (const bool oversample : {false, true}) {
        SCOPED_TRACE(rate);
        SCOPED_TRACE(channels);
        SCOPED_TRACE(oversample);
        const auto render = [&](bool wet) {
          ChainTestProcessor proc;
          if (oversample) {
            proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1);
            proc.parameters.getParameter("osFactor")->setValueNotifyingHost(1);  // 8x
          }
          prepare(proc, block, channels, rate);
          const auto latency = proc.getLatencySamples();
          if (wet)
            delay(proc, 100);
          juce::AudioBuffer<float> audio(channels, block);
          juce::MidiBuffer midi;
          std::vector<float> out;
          for (int i = -64; i * block < rate / 5; ++i) {
            audio.clear();
            // A single host sample can fall between decimation phases.
            if (i == 0)
              for (int ch = 0; ch < channels; ++ch)
                for (int j = 0; j <= 32; ++j)
                  audio.setSample(ch, j, static_cast<float>(0.25 * (1 - std::cos(j * kPi / 16))));
            proc.processBlock(audio, midi);
            if (i >= 0)
              out.insert(out.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
          }
          EXPECT_EQ(proc.getLatencySamples(), latency);
          return out;
        };
        auto expected = render(false);
        const auto wet = render(true);
        ASSERT_GT(*std::max_element(expected.begin(), expected.end()), 0.1f);
        expected.insert(expected.begin(), rate / 10, 0.0f);
        expected.resize(wet.size());
        EXPECT_LT(settledMaxChannelDiff(wet, expected, 0), 0.001f);
      }
    }
  }
}

// At 48 kHz a wet-only integral delay must have no dry leak or other hits.
// The output DC blocker contributes a small decaying tail after the impulse.
void expectHit(const std::vector<float>& out, int sample) {
  ASSERT_LT(static_cast<size_t>(sample), out.size());
  EXPECT_NEAR(out[sample], 0.5f, 0.001f);
  float leak = 0;
  for (int i = 0; i < static_cast<int>(out.size()); ++i) {
    if (!std::isfinite(out[i]))
      FAIL() << "non-finite sample at " << i;
    if (i != sample)
      leak = std::max(leak, std::abs(out[i]));
  }
  EXPECT_LT(leak, 0.001f);
}

TEST(TimeEffectsProcessorTest, DualMonoKeepsEachPlayersEffectsIndependent) {
  constexpr int frames = 64 * 512;
  const auto bass = makeSine(frames, 82.41, 0.3f);
  const auto guitar = makeSine(frames, 369.99, 0.12f);
  const std::vector<float> silence(frames);

  const auto render = [](ChainEffect kind, const auto& left, const auto& right) {
    ChainTestProcessor proc;
    prepare(proc);
    proc.setInputMode(TONE3000Processor::InputMode::DualMono);
    if (kind != ChainEffect::none) {
      const auto id = proc.addEffect(kind);
      EXPECT_TRUE(proc.setBlockParam(id, "mix", 1));
      if (kind == ChainEffect::delay || kind == ChainEffect::echo)
        EXPECT_TRUE(proc.setBlockParam(id, "fxTime", 40));
      if (kind == ChainEffect::delay) {
        EXPECT_TRUE(proc.setBlockParam(id, "fxPingPong", 1));
        EXPECT_TRUE(proc.setBlockParam(id, "fxDuck", 0.8));
      }
      if (kind == ChainEffect::whammy)
        EXPECT_TRUE(proc.setBlockParam(id, "fxPedal", 1));
      for (const auto& control : effectControls(kind))
        if (control.member == &EffectParams::fxStereo)
          EXPECT_TRUE(proc.setBlockParam(id, control.key, 90));
    }
    proc.prepareToPlay(kFs, 512);  // prime the image matrix for Dual Mono
    EXPECT_TRUE(proc.dualMonoEngaged());
    return processStereoLR(proc, left, right);
  };

  const auto dry = render(ChainEffect::none, bass, guitar);
  for (auto kind : allEffects) {
    SCOPED_TRACE(effectTitle(kind));
    // Both solos use the left jack. The right jack must give the same mono
    // phase, and neither player's pitch or level may steer the other.
    const auto [bassOnly, quiet] = render(kind, bass, silence);
    const auto guitarOnly = render(kind, guitar, silence).first;
    const auto [left, right] = render(kind, bass, guitar);
    EXPECT_TRUE(quiet == silence);
    EXPECT_TRUE(left == bassOnly);
    EXPECT_TRUE(right == guitarOnly);
    constexpr size_t settled = 8192;
    EXPECT_GT(settledMaxChannelDiff(left, silence, settled), 1e-3f);
    EXPECT_GT(settledMaxChannelDiff(right, silence, settled), 1e-3f);
    EXPECT_GT(settledMaxChannelDiff(left, dry.first, settled), 1e-3f);
    EXPECT_GT(settledMaxChannelDiff(right, dry.second, settled), 1e-3f);
  }
}

TEST(TimeEffectsProcessorTest, SharedHeadAndTailSurroundIndependentLanes) {
  ChainTestProcessor proc;
  prepare(proc);
  proc.setStereoMode(true);
  const auto head = delay(proc, 20);
  const auto left = delay(proc, 30);
  ASSERT_TRUE(proc.setChainBranch("left", head));
  ASSERT_TRUE(proc.setChainMerge("left", left));
  const auto rightSlots = slots(proc, "chainRight");
  const auto tailSlots = slots(proc, "chainTail");
  ASSERT_FALSE(rightSlots.empty());
  ASSERT_FALSE(tailSlots.empty());
  const auto right = fixedFlanger(proc, rightSlots.front());
  const auto tail = delay(proc, 40, tailSlots.front());
  EXPECT_EQ(slots(proc, "chainHead"), LaneIds{head});
  EXPECT_EQ(slots(proc), LaneIds{left});
  EXPECT_EQ(slots(proc, "chainRight"), LaneIds{right});
  const auto routed = proc.getChainState(-1);
  EXPECT_EQ(routed["chainTail"][0]["blockId"].toString().toStdString(), tail);

  constexpr int onset = 4096;
  std::vector<float> in(12288);
  in[onset] = 0.5f;
  const auto [l, r] = processStereo(proc, in);
  expectHit(l, onset + (20 + 30 + 40) * 48);
  expectHit(r, onset + (20 + 3 + 40) * 48);

  letAudioGoIdle();
  ASSERT_TRUE(proc.moveBlockToChain(right, "left", 0));
  const auto [movedL, movedR] = processStereo(proc, in);
  expectHit(movedL, onset + (20 + 3 + 30 + 40) * 48);
  expectHit(movedR, onset + (20 + 40) * 48);
}

TEST(TimeEffectsProcessorTest, DuplicatesAndClipboardHaveIndependentTimeAndHistory) {
  ChainTestProcessor proc;
  prepare(proc);
  const auto first = delay(proc, 20);
  const auto second = proc.duplicateChainBlock(first, "left", 1);
  ASSERT_FALSE(second.empty());
  ASSERT_NE(first, second);
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.04, 0.0001);
  ASSERT_TRUE(proc.setBlockParam(second, "fxTime", 30));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.05, 0.0001);
  ASSERT_TRUE(proc.copyChainBlock(second));
  ASSERT_TRUE(proc.removeChainBlock(second));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.02, 0.0001);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.05, 0.0001);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.02, 0.0001);
  const auto pasted = proc.pasteChainBlock("left", 1);
  ASSERT_FALSE(pasted.empty());
  EXPECT_NE(pasted, second);
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto state = proc.getChainState(-1);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][0]["params"]["fxTime"]), 20);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][1]["params"]["fxTime"]), 30);
  std::vector<float> in(8192);
  in[4096] = 0.5f;
  expectHit(processStereo(proc, in).first, 4096 + 50 * 48);
}

TEST(TimeEffectsProcessorTest, MovingAnEchoBetweenCallbacksCannotReplayTheOldPath) {
  for (const bool across : {false, true}) {
    SCOPED_TRACE(across ? "move left to right" : "reorder within left");
    ChainTestProcessor proc;
    prepare(proc);
    proc.setStereoMode(true);
    const auto echo = delay(proc, 100);
    fixedFlanger(proc);
    std::vector<float> note(4608);
    note[4096] = 0.5f;
    processStereo(proc, note);  // still 4288 frames until the first delayed sample
    // No callback observes the mute. Both lanes are one channel wide, so
    // changing channel count cannot accidentally reset the line either.
    letAudioGoIdle();
    if (across) {
      ASSERT_TRUE(proc.moveBlockToChain(echo, "right", 0));
    } else {
      auto order = slots(proc);
      ASSERT_GE(order.size(), 2u);
      std::swap(order[0], order[1]);
      ASSERT_TRUE(proc.reorderChainBlocks(order));
    }
    note.resize(10240);
    const auto [l, r] = processStereo(proc, note);
    expectHit(l, 4096 + (across ? 3 : 103) * 48);
    expectHit(r, 4096 + (across ? 100 : 0) * 48);
  }
}

TEST(TimeEffectsProcessorTest, RejectsStaleSlotsAndUnrelatedControlsWithoutAnUndoStep) {
  ChainTestProcessor proc;
  const auto empty = slots(proc);
  ASSERT_GE(empty.size(), 3u);
  const auto id = proc.addEffect(ChainEffect::delay, empty[2]);
  ASSERT_FALSE(id.empty());
  ASSERT_EQ(slots(proc)[2], id);
  EXPECT_TRUE(proc.addEffect(ChainEffect::flanger, empty[2]).empty());
  EXPECT_TRUE(proc.addEffect(ChainEffect::flanger, id).empty());
  EXPECT_TRUE(proc.addEffect(ChainEffect::none).empty());
  EXPECT_FALSE(proc.setBlockParam(id, "fxTime", std::numeric_limits<double>::quiet_NaN()));
  EXPECT_FALSE(proc.setBlockParam(id, "fxRate", 0.9));
  EXPECT_FALSE(proc.setBlockParam(id, "normalize", 1));
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(slots(proc), empty);

  proc.setStereoMode(true);
  const auto right = slots(proc, "chainRight");
  ASSERT_FALSE(right.empty());
  proc.setStereoMode(false);
  EXPECT_TRUE(proc.addEffect(ChainEffect::delay, right.front()).empty());
  proc.setStereoMode(true);
  EXPECT_EQ(slots(proc, "chainRight"), right);
}

TEST(TimeEffectsProcessorTest, PreparedEffectsStartAtTheSavedInputAndOutputGains) {
  ChainTestProcessor proc;
  const auto echo = delay(proc, 10);
  ASSERT_TRUE(proc.setBlockParam(echo, "inputGain", 0.25));
  ASSERT_TRUE(proc.setBlockParam(echo, "outputGain", 0.375));
  prepare(proc);
  std::vector<float> impulse(1024);
  impulse[32] = 0.5f;
  const auto audio = processStereo(proc, impulse).first;
  EXPECT_NEAR(audio[512], 0.5f * juce::Decibels::decibelsToGain(-18.0f), 0.0002f);
}

TEST(TimeEffectsProcessorTest, BlockPowerStompFollowsTheSignalPathAfterReordering) {
  ChainTestProcessor proc;
  prepare(proc);
  const auto echo = delay(proc, 20);
  const auto sweep = proc.addEffect(ChainEffect::flanger);
  ASSERT_FALSE(sweep.empty());
  auto order = slots(proc);
  ASSERT_GE(order.size(), 3u);
  std::swap(order[0], order[2]);  // empty slot, flanger, delay
  ASSERT_TRUE(proc.reorderChainBlocks(order));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block1Power", 72));
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 72, 127), 0);
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 72, 0), 16);
  juce::AudioBuffer<float> audio(2, 64);
  audio.clear();
  proc.processBlock(audio, midi);
  juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
  const auto state = proc.getChainState(-1);
  EXPECT_EQ(state["chain"][1]["blockId"].toString().toStdString(), sweep);
  EXPECT_FALSE(static_cast<bool>(state["chain"][1]["params"]["enabled"]));
  EXPECT_EQ(state["chain"][2]["blockId"].toString().toStdString(), echo);
  EXPECT_TRUE(static_cast<bool>(state["chain"][2]["params"]["enabled"]));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.02, 0.0001);
}

TEST(TimeEffectsProcessorTest, ResetHostBypassBlockPowerAndTuningFlushOldNotes) {
  constexpr int block = 2048;
  enum class Interrupt { reset, bypass, power, tune };
  for (auto action : {Interrupt::reset, Interrupt::bypass, Interrupt::power, Interrupt::tune}) {
    SCOPED_TRACE(static_cast<int>(action));
    ChainTestProcessor proc;
    prepare(proc, block);
    const auto echo = delay(proc, 100);
    processStereo(proc, std::vector<float>(2 * block), block);

    // Both fades (20 ms tuner, 25 ms block power) finish within one
    // callback. Release immediately so there's no extra muted callback.
    if (action == Interrupt::tune) {
      proc.setTunerEnabled(true);
      proc.setTunerMuted(true);
    }
    std::vector<float> note(block);
    note[1300] = 0.5f;
    processStereo(proc, note, block);
    if (action == Interrupt::tune) {
      proc.setTunerEnabled(false);
      proc.reset();  // A concurrent reset must not eat the first unmuted note.
    } else if (action == Interrupt::bypass) {
      juce::AudioBuffer<float> audio(2, block);
      juce::MidiBuffer midi;
      audio.clear();
      proc.processBlockBypassed(audio, midi);
    } else if (action == Interrupt::power) {
      ASSERT_TRUE(proc.setBlockParam(echo, "enabled", 0));
      EXPECT_DOUBLE_EQ(proc.getTailLengthSeconds(), 2.0);
      expectHit(processStereo(proc, note, block).first, 1300);
      ASSERT_TRUE(proc.setBlockParam(echo, "enabled", 1));
    } else {
      proc.reset();
    }

    // Neither the old nor the bypassed note may return. Only the fresh
    // note arrives, exactly 100 ms late, with no dry block on unmute.
    std::vector<float> fresh(4 * block);
    const int hit = action == Interrupt::tune ? 64 : block;
    fresh[hit] = 0.5f;
    expectHit(processStereo(proc, fresh, block).first, hit + 4800);
  }
}

TEST(TimeEffectsProcessorTest, ResetCannotFeedTheLastSampleBackIntoDelay) {
  for (const auto& [rate, pitch] : {std::pair{48000, false}, std::pair{44100, false}, std::pair{48000, true}}) {
    SCOPED_TRACE(rate);
    SCOPED_TRACE(pitch);
    // At 44.1 kHz this is smaller than the resampler's prefill.
    constexpr int block = 16;
    ChainTestProcessor proc;
    proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1);
    proc.parameters.getParameter("osFactor")->setValueNotifyingHost(0);  // 2x
    proc.parameters.getParameter("pitchEnabled")->setValueNotifyingHost(pitch ? 1 : 0);
    proc.parameters.getParameter("pitchMix")->setValueNotifyingHost(0);
    prepare(proc, block, 2, rate);
    delay(proc, 50);
    std::vector<float> note(8192);
    note.back() = 0.5f;
    processStereo(proc, note, block);
    proc.reset();
    const std::vector<float> silence(4096);
    const auto cleared = processStereo(proc, silence, block);
    EXPECT_EQ(cleared.first, silence);
    EXPECT_EQ(cleared.second, silence);
    // The same impulse still reaches the delay when there is no reset.
    processStereo(proc, note, block);
    const auto ringing = processStereo(proc, silence, block);
    EXPECT_GT(settledMaxChannelDiff(ringing.first, silence, 0), 0.05f);
  }
}

TEST(TimeEffectsProcessorTest, ResetDropsTheUpstreamIrTailAndKeepsTheNextNote) {
  // Reset partway through a 128-frame chunk. The new tail starts mid-block.
  constexpr int block = 96;
  for (const bool offline : {false, true}) {
    SCOPED_TRACE(offline);
    ChainTestProcessor proc;
    proc.setNonRealtime(offline);
    proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1);
    proc.parameters.getParameter("osFactor")->setValueNotifyingHost(0);
    prepare(proc, block);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    left.appendChild(makeIrBlockTree("room", 1, 100, "reverb-ir-stereo-test.wav"), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    ASSERT_TRUE(waitForChainLoaded(proc));
    delay(proc, 50);

    // Both the head and the worker have audio queued. Nothing has reached
    // the output yet because the fully wet delay holds it for 2400 frames.
    std::vector<float> note(97 * block);
    note[note.size() - 1400] = note.back() = 0.5f;
    processStereo(proc, note, block);
    proc.reset();
    const std::vector<float> silence(80 * block);
    const auto cleared = processStereo(proc, silence, block);
    EXPECT_EQ(cleared.first, silence);
    EXPECT_EQ(cleared.second, silence);

    proc.reset();
    auto fresh = silence;
    fresh.front() = 0.5f;
    const auto ringing = processStereo(proc, fresh, block);
    EXPECT_GT(settledMaxChannelDiff(ringing.first, silence, 2400 + 2 * kIrTailSplit), 1.0e-4f);
  }
}

TEST(TimeEffectsProcessorTest, OfflineTailSurvivesRingWrapAfterRepeatedResets) {
  using Conv = juce::dsp::Convolution;
  auto convolver = std::make_unique<Conv>();
  juce::AudioBuffer<float> impulse(1, 1);
  impulse.setSample(0, 0, 1.0f);
  convolver->loadImpulseResponse(std::move(impulse), 48000, Conv::Stereo::no, Conv::Trim::no,
                                 Conv::Normalise::no);
  convolver->prepare({48000, kIrTailChunk, 1});
  IrTail tail(std::move(convolver));
  constexpr int n = 256;
  juce::AudioBuffer<float> data(1, n);
  juce::dsp::AudioBlock<float> block(data);
  // The last reset is one callback before the input ring wraps. Only
  // this note should reach the delayed output, exactly one split later.
  for (int i = n - IrTail::kRing; i <= kIrTailSplit; i += n) {
    if (i <= 0) tail.reset();
    data.clear();
    if (i == 0) data.setSample(0, 0, 0.5f);
    tail.push(block, false);
    data.clear();
    tail.addTo(block);
    EXPECT_NEAR(data.getSample(0, 0), i == kIrTailSplit ? 0.5f : 0.0f, 1.0e-5f) << i;
  }
}

TEST(TimeEffectsProcessorTest, AutoAlignIgnoresDelayAndNeverStoresTheSweepOrMutedInput) {
  constexpr int block = 256;
  ChainTestProcessor proc;
  prepare(proc, block);
  proc.setStereoMode(true);
  delay(proc, 750);  // Left only: measuring through this delay would fail.
  proc.startAutoOffset();
  auto captured = std::vector<float>(120 * block);
  captured[100 * block] = 0.5f;  // 533 ms: capture done, analysis still pending
  processStereo(proc, captured, block);
  const auto result = proc.pollAutoOffset();
  ASSERT_EQ(result["state"].toString(), "done");
  EXPECT_NEAR(static_cast<double>(result["matchedMs"]), 0.0, 0.05);
  std::vector<float> fresh(176 * block);
  fresh[4096] = 0.5f;
  const auto [l, r] = processStereo(proc, fresh, block);
  expectHit(l, 4096 + 36000);
  expectHit(r, 4096);
}

TEST(TimeEffectsProcessorTest, LosingStereoDuringAlignmentCannotExposeADryBlock) {
  constexpr int block = 256;
  ChainTestProcessor proc;
  prepare(proc, block);
  proc.setStereoMode(true);
  delay(proc, 100);
  proc.startAutoOffset();
  processStereo(proc, std::vector<float>(100 * block), block);
  letAudioGoIdle();
  proc.setStereoMode(false);  // cancels the captured probe inside the next callback

  std::vector<float> in(24 * block);
  in[200] = 0.5f;          // still covered by the probe mute
  in[block + 200] = 0.5f;  // fresh input after cancellation
  expectHit(processStereo(proc, in, block).first, block + 200 + 4800);
}

TEST(TimeEffectsProcessorTest, PresetsStageEffectsAndProjectsRestoreThemWithoutModelData) {
  struct TempPresets {
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("t3k-fx-" + juce::Uuid().toString());
    ~TempPresets() { dir.deleteRecursively(); }
  } temp;
  ASSERT_TRUE(temp.dir.createDirectory().wasOk());
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(temp.dir);
  prepare(proc);
  juce::MemoryBlock dry;
  proc.getStateInformation(dry);
  const auto echo = delay(proc, 60);
  const auto sweep = proc.addEffect(ChainEffect::flanger);
  ASSERT_FALSE(sweep.empty());
  ASSERT_TRUE(proc.setBlockParam(sweep, "fxRate", 1.25));
  ASSERT_TRUE(proc.setBlockParam(sweep, "fxDepth", 0.7));
  ASSERT_TRUE(proc.setBlockParam(sweep, "fxFeedback", -0.65));
  ASSERT_TRUE(proc.setBlockParam(sweep, "mix", 0.4));
  ASSERT_TRUE(proc.setBlockParam(sweep, "enabled", 0));
  const auto presetId = proc.savePreset("Echo and sweep")["id"].toString();
  ASSERT_TRUE(presetId.isNotEmpty());
  ASSERT_TRUE(proc.resetToDefault());

  // A recent callback makes loadPreset take the real staging path. Stop
  // the device before pumping the splice so it needn't wait for a fade.
  auto* messages = juce::MessageManager::getInstance();
  processStereo(proc, std::vector<float>(512));
  ASSERT_TRUE(proc.loadPreset(presetId));
  EXPECT_NE(proc.getChainState(-1)["preset"]["id"].toString(), presetId);
  letAudioGoIdle();
  const auto start = juce::Time::getMillisecondCounter();
  while (proc.getChainState(-1)["preset"]["id"].toString() != presetId &&
         juce::Time::getMillisecondCounter() - start < 5000)
    messages->runDispatchLoopUntil(10);
  ASSERT_EQ(proc.getChainState(-1)["preset"]["id"].toString(), presetId);
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.06, 0.0001);

  juce::MemoryBlock data;
  proc.getStateInformation(data);
  ASSERT_GT(data.getSize(), 4u);
  const auto tree = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                 data.getSize() - 4);
  const auto lane = tree.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
  for (int i = 0; i < 2; ++i) {
    const auto block = lane.getChild(i);
    EXPECT_EQ(block["type"].toString(), "insert");  // old readers play this slot dry
    EXPECT_EQ(block["effectType"].toString(), i == 0 ? "delay" : "flanger");
    EXPECT_FALSE(block.hasProperty("toneJson"));
    EXPECT_FALSE(block.hasProperty("activeModelId"));
    EXPECT_FALSE(block.getChildWithName("ModelCache").isValid());
  }
  ChainTestProcessor restored;
  restored.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
  prepare(restored);
  ASSERT_TRUE(waitForChainLoaded(restored));
  const auto state = restored.getChainState(-1);
  const auto first = state["chain"][0], second = state["chain"][1];
  EXPECT_EQ(first["kind"].toString(), "effect");
  EXPECT_EQ(first["effect"].toString(), "delay");
  EXPECT_EQ(first["blockId"].toString().toStdString(), echo);
  EXPECT_EQ(second["effect"].toString(), "flanger");
  EXPECT_EQ(second["blockId"].toString().toStdString(), sweep);
  EXPECT_FLOAT_EQ(static_cast<float>(second["params"]["fxRate"]), 1.25f);
  EXPECT_FLOAT_EQ(static_cast<float>(second["params"]["fxDepth"]), 0.7f);
  EXPECT_FLOAT_EQ(static_cast<float>(second["params"]["fxFeedback"]), -0.65f);
  EXPECT_FLOAT_EQ(static_cast<float>(second["params"]["mix"]), 0.4f);
  EXPECT_FALSE(static_cast<bool>(second["params"]["enabled"]));
  std::vector<float> in(8192);
  in[4096] = 0.5f;
  expectHit(processStereo(restored, in).first, 4096 + 60 * 48);

  letAudioGoIdle();
  restored.setStateInformation(dry.getData(), static_cast<int>(dry.getSize()));
  ASSERT_TRUE(waitForChainLoaded(restored));
  EXPECT_DOUBLE_EQ(restored.getTailLengthSeconds(), 2.0);
  expectHit(processStereo(restored, in).first, 4096);
}

}  // namespace
