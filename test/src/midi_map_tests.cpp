// MIDI mapping engine tests
//
// MidiMapper driven through the real processor (headless build), the way
// processBlock feeds it. These pin the mapping contracts that footswitch
// hardware depends on:
//
//   - learn captures a CC and the mapping round-trips through getState,
//   - setCcMapping assigns a typed CC without learn, validates its input,
//     and supersedes an armed learn on the same target,
//   - CC press detection: momentary switches (127 then 0) fire once per
//     stomp, and switches that only ever send low values still fire on
//     every press (the "works for notes but not CC" field report),
//   - note-ons always toggle,
//   - CC on a continuous parameter tracks absolutely,
//   - block-power targets deliver their position and lane (left / right),
//   - preset prev/next virtual targets deliver coalesced step deltas,
//   - the tuner target delivers one toggle per stomp,
//   - program changes deliver their program number unmapped.
//
// The mapper defers non-parameter work to the message thread via
// AsyncUpdater, so these tests pump the dispatch loop (the test target
// builds with JUCE_MODAL_LOOPS_PERMITTED=1 for runDispatchLoopUntil).
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

namespace {

// Deliver pending AsyncUpdater callbacks (learn commits, preset steps).
void pumpMessages(int ms = 20) {
  juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

juce::MidiBuffer ccEvent(int number, int value, int channel = 1) {
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(channel, number, value), 0);
  return midi;
}

juce::MidiBuffer noteOnEvent(int note, int channel = 1) {
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::noteOn(channel, note, (juce::uint8)100), 0);
  return midi;
}

// Arm learn for `targetId` and answer with the given event; the mapping
// exists once the async commit lands.
void learn(TONE3000Processor& proc, const juce::String& targetId, const juce::MidiBuffer& midi) {
  proc.midiMapper.startLearn(targetId);
  pumpMessages();
  proc.midiMapper.processMidi(midi);
  pumpMessages();
}

float paramValue(TONE3000Processor& proc, const char* id) {
  return proc.parameters.getRawParameterValue(id)->load();
}

TEST(MidiMapperTest, LearnCapturesCcAndRoundTripsThroughState) {
  TONE3000Processor proc;
  learn(proc, "gateEnabled", ccEvent(24, 0));

  const juce::var state = proc.midiMapper.getState();
  const auto* mappings = state["mappings"].getArray();
  ASSERT_NE(mappings, nullptr);
  ASSERT_EQ(mappings->size(), 1);
  EXPECT_EQ((*mappings)[0]["targetId"].toString(), "gateEnabled");
  EXPECT_EQ((*mappings)[0]["source"].toString(), "cc");
  EXPECT_EQ(static_cast<int>((*mappings)[0]["number"]), 24);
  EXPECT_TRUE(state["learnTargetId"].toString().isEmpty()) << "learn must disarm after capture";
}

TEST(MidiMapperTest, SetCcMappingAssignsWithoutLearn) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("inputLevel", 11));

  const juce::var state = proc.midiMapper.getState();
  const auto* mappings = state["mappings"].getArray();
  ASSERT_NE(mappings, nullptr);
  ASSERT_EQ(mappings->size(), 1);
  EXPECT_EQ((*mappings)[0]["targetId"].toString(), "inputLevel");
  EXPECT_EQ((*mappings)[0]["source"].toString(), "cc");
  EXPECT_EQ(static_cast<int>((*mappings)[0]["number"]), 11);

  proc.midiMapper.processMidi(ccEvent(11, 127));
  EXPECT_NEAR(paramValue(proc, "inputLevel"),
              proc.parameters.getParameter("inputLevel")->convertFrom0to1(1.0f), 1e-4f);
}

TEST(MidiMapperTest, SetCcMappingValidatesAndSupersedesLearn) {
  TONE3000Processor proc;
  EXPECT_FALSE(proc.midiMapper.setCcMapping("inputLevel", 128));
  EXPECT_FALSE(proc.midiMapper.setCcMapping("inputLevel", -1));
  EXPECT_FALSE(proc.midiMapper.setCcMapping("noSuchTarget", 1));

  // Typing while the same target is listening replaces the learn: the map
  // holds the typed CC and the armed state clears.
  proc.midiMapper.startLearn("gateEnabled");
  pumpMessages();
  ASSERT_TRUE(proc.midiMapper.setCcMapping("gateEnabled", 24));
  pumpMessages();

  const juce::var state = proc.midiMapper.getState();
  EXPECT_TRUE(state["learnTargetId"].toString().isEmpty()) << "typed CC must disarm the learn";
  const float initial = paramValue(proc, "gateEnabled");
  proc.midiMapper.processMidi(ccEvent(24, 127));
  EXPECT_NE(paramValue(proc, "gateEnabled"), initial);
}

TEST(MidiMapperTest, LowValueOnlyCcFiresEveryPress) {
  // A footswitch programmed to send only low values (value 0 per press) must
  // toggle on every message; a plain "value ≥ 64" press gate drops all of
  // them, which is exactly the field report this pins down.
  TONE3000Processor proc;
  learn(proc, "gateEnabled", ccEvent(24, 0));

  const float initial = paramValue(proc, "gateEnabled");
  proc.midiMapper.processMidi(ccEvent(24, 0));
  EXPECT_NE(paramValue(proc, "gateEnabled"), initial) << "first low-value press dropped";
  proc.midiMapper.processMidi(ccEvent(24, 0));
  EXPECT_EQ(paramValue(proc, "gateEnabled"), initial) << "second low-value press dropped";
}

TEST(MidiMapperTest, MomentaryCcFiresOncePerStomp) {
  // A momentary switch sends 127 on press and 0 on release: the pair must
  // flip the target once, not twice, and the next stomp must fire again.
  TONE3000Processor proc;
  learn(proc, "gateEnabled", ccEvent(25, 127));

  const float initial = paramValue(proc, "gateEnabled");
  proc.midiMapper.processMidi(ccEvent(25, 127));
  const float afterPress = paramValue(proc, "gateEnabled");
  EXPECT_NE(afterPress, initial);
  proc.midiMapper.processMidi(ccEvent(25, 0));
  EXPECT_EQ(paramValue(proc, "gateEnabled"), afterPress) << "release must not re-toggle";

  proc.midiMapper.processMidi(ccEvent(25, 127));
  EXPECT_EQ(paramValue(proc, "gateEnabled"), initial);
  proc.midiMapper.processMidi(ccEvent(25, 0));
  EXPECT_EQ(paramValue(proc, "gateEnabled"), initial);
}

TEST(MidiMapperTest, NoteOnAlwaysToggles) {
  TONE3000Processor proc;
  learn(proc, "gateEnabled", noteOnEvent(40));

  const float initial = paramValue(proc, "gateEnabled");
  proc.midiMapper.processMidi(noteOnEvent(40));
  EXPECT_NE(paramValue(proc, "gateEnabled"), initial);
  proc.midiMapper.processMidi(noteOnEvent(40));
  EXPECT_EQ(paramValue(proc, "gateEnabled"), initial);

  // Notifications run outside the map lock. The second event must still
  // see the first write when both arrive in one callback.
  auto pair = noteOnEvent(40);
  pair.addEvent(juce::MidiMessage::noteOn(1, 40, (juce::uint8)100), 1);
  proc.midiMapper.processMidi(pair);
  EXPECT_EQ(paramValue(proc, "gateEnabled"), initial);
}

TEST(MidiMapperTest, CcOnContinuousParameterIsAbsolute) {
  TONE3000Processor proc;
  learn(proc, "inputLevel", ccEvent(11, 64));

  proc.midiMapper.processMidi(ccEvent(11, 127));
  EXPECT_NEAR(paramValue(proc, "inputLevel"),
              proc.parameters.getParameter("inputLevel")->convertFrom0to1(1.0f), 1e-4f);
  proc.midiMapper.processMidi(ccEvent(11, 0));
  EXPECT_NEAR(paramValue(proc, "inputLevel"),
              proc.parameters.getParameter("inputLevel")->convertFrom0to1(0.0f), 1e-4f);
}

TEST(MidiMapperTest, BlockPowerTargetsRouteToTheirLane) {
  // "blockNPower" is the Left lane, "rightBlockNPower" the Right lane;
  // deliveries must carry both the position and the lane.
  TONE3000Processor proc;
  learn(proc, "block1Power", ccEvent(30, 127));
  learn(proc, "rightBlock2Power", ccEvent(31, 127));

  std::vector<std::pair<int, bool>> toggles;
  proc.midiMapper.onBlockPowerToggle = [&toggles](int index, bool right) {
    toggles.emplace_back(index, right);
  };

  proc.midiMapper.processMidi(ccEvent(30, 127));
  proc.midiMapper.processMidi(ccEvent(31, 127));
  pumpMessages();

  ASSERT_EQ(toggles.size(), 2u);
  EXPECT_EQ(toggles[0], std::make_pair(0, false));
  EXPECT_EQ(toggles[1], std::make_pair(1, true));
}

TEST(MidiMapperTest, PresetStepTargetsDeliverCoalescedDeltas) {
  TONE3000Processor proc;
  learn(proc, "presetNext", ccEvent(26, 127));
  learn(proc, "presetPrevious", ccEvent(27, 127));

  // Observe the mapper's delivery instead of loading real presets (the
  // processor's own hook walks the on-disk preset list).
  std::vector<int> deltas;
  proc.midiMapper.onPresetStep = [&deltas](int delta) { deltas.push_back(delta); };

  // One next stomp (momentary pair) → one +1.
  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.processMidi(ccEvent(26, 0));
  pumpMessages();
  ASSERT_EQ(deltas.size(), 1u);
  EXPECT_EQ(deltas[0], 1);

  // One previous stomp → one -1.
  proc.midiMapper.processMidi(ccEvent(27, 127));
  pumpMessages();
  ASSERT_EQ(deltas.size(), 2u);
  EXPECT_EQ(deltas[1], -1);

  // Two rapid next presses before the async hop coalesce into one +2,
  // landing two presets ahead, same as delivering them separately.
  deltas.clear();
  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  ASSERT_EQ(deltas.size(), 1u);
  EXPECT_EQ(deltas[0], 2);
}

TEST(MidiMapperTest, TunerTargetTogglesOncePerStomp) {
  TONE3000Processor proc;
  learn(proc, "tuner", ccEvent(28, 127));

  int toggles = 0;
  proc.midiMapper.onTunerToggle = [&toggles] { ++toggles; };

  proc.midiMapper.processMidi(ccEvent(28, 127));
  proc.midiMapper.processMidi(ccEvent(28, 0));
  pumpMessages();
  EXPECT_EQ(toggles, 1);

  // Two presses before the async hop cancel out.
  proc.midiMapper.processMidi(ccEvent(28, 127));
  proc.midiMapper.processMidi(ccEvent(28, 127));
  pumpMessages();
  EXPECT_EQ(toggles, 1);

  // The mapping survives a state round trip.
  TONE3000Processor restored;
  restored.midiMapper.restoreFromValueTree(proc.midiMapper.toValueTree());
  const juce::var state = restored.midiMapper.getState();
  const auto* mappings = state["mappings"].getArray();
  ASSERT_NE(mappings, nullptr);
  ASSERT_EQ(mappings->size(), 1);
  EXPECT_EQ((*mappings)[0]["targetId"].toString(), "tuner");
}

TEST(MidiExpressionTest, OneCcDrivesIndependentRangesAndRelearnKeepsTheRange) {
  TONE3000Processor proc;
  auto& map = proc.midiMapper;
  EXPECT_FALSE(map.advancedEnabled());
  EXPECT_FALSE(map.setCcMapping("block1Mix", 11));
  EXPECT_FALSE(map.setExpression("inputLevel", 11, 40, 65));
  map.setAdvanced(true);
  EXPECT_FALSE(map.setExpression("gateEnabled", 11, 0, 100));
  EXPECT_FALSE(map.setExpression("pitchWindow", 11, 0, 100));
  EXPECT_FALSE(map.setExpression("block1Power", 11, 0, 100));
  EXPECT_FALSE(map.setExpression("block13Mix", 11, 0, 100));
  EXPECT_FALSE(map.setExpression("inputLevel", 128, 0, 100));
  EXPECT_FALSE(map.setExpression("inputLevel", 11, -1, 100));
  EXPECT_FALSE(map.setExpression("inputLevel", 11, 0, 101));
  ASSERT_TRUE(map.setExpression("inputLevel", 11, 40, 65));
  ASSERT_TRUE(map.setExpression("outputLevel", 11, 85, 15));
  auto* input = proc.parameters.getParameter("inputLevel");
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(input, nullptr);
  ASSERT_NE(output, nullptr);
  map.setChannelFilter(2);
  for (int value : {0, 64, 127}) {
    map.processMidi(ccEvent(11, value, 2));
    EXPECT_NEAR(input->getValue(), 0.4f + 0.25f * value / 127.0f, 6e-5f);
    EXPECT_NEAR(output->getValue(), 0.85f - 0.7f * value / 127.0f, 6e-5f);
  }
  map.processMidi(ccEvent(11, 0, 1));
  EXPECT_NEAR(input->getValue(), 0.65f, 1e-5f);
  learn(proc, "outputLevel", ccEvent(12, 0, 2));
  map.processMidi(ccEvent(12, 0, 2));
  EXPECT_NEAR(output->getValue(), 0.85f, 1e-5f);
  map.setAdvanced(false);
  map.processMidi(ccEvent(12, 127, 2));
  EXPECT_NEAR(output->getValue(), 0.85f, 1e-5f);
  map.startLearn("inputLevel");
  map.restoreFromValueTree({});
  EXPECT_TRUE(map.getState()["learnTargetId"].toString().isEmpty());
  EXPECT_FALSE(map.advancedEnabled());
  EXPECT_TRUE(map.getState()["mappings"].getArray()->isEmpty());
}

TEST(MidiExpressionTest, OlderReadersCannotTurnPausedOrReversedRangesIntoFullSweeps) {
  TONE3000Processor proc;
  auto& map = proc.midiMapper;
  map.setAdvanced(true);
  ASSERT_TRUE(map.setExpression("outputLevel", 11, 85, 15));
  ASSERT_TRUE(map.setCcMapping("inputLevel", 12));
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(output, nullptr);
  for (bool enabled : {true, false}) {
    map.setAdvanced(enabled);
    auto state = map.toValueTree();
    // The released reader accepts only Mapping children.
    ASSERT_EQ(state.getNumChildren(), 2);
    EXPECT_EQ(state.getChildWithName("Mapping")["targetId"].toString(), "inputLevel");
    auto range = state.getChildWithName("RangeMapping");
    ASSERT_EQ(range["targetId"].toString(), "outputLevel");
    map.restoreFromValueTree(state);
    output->setValueNotifyingHost(0.5f);
    map.processMidi(ccEvent(11, 127));
    EXPECT_NEAR(output->getValue(), enabled ? 0.15f : 0.5f, 1e-5f);
  }
}

TEST(MidiExpressionTest, RejectsDamagedRangesAndReadsEarlierSingleEndpointSessions) {
  TONE3000Processor proc;
  auto& map = proc.midiMapper;
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(output, nullptr);
  juce::ValueTree state("MidiMappings");
  juce::ValueTree old("Mapping");
  old.setProperty("targetId", "outputLevel", nullptr);
  old.setProperty("source", "cc", nullptr);
  old.setProperty("number", 11, nullptr);
  old.setProperty("end", 15, nullptr);
  state.appendChild(old, nullptr);
  map.restoreFromValueTree(state);
  map.setAdvanced(true);
  map.processMidi(ccEvent(11, 127));
  EXPECT_NEAR(output->getValue(), 0.15f, 1e-5f);

  auto expectDropped = [&] {
    map.restoreFromValueTree(state);
    EXPECT_EQ(map.toValueTree().getNumChildren(), 0);
    output->setValueNotifyingHost(0.5f);
    map.processMidi(ccEvent(11, 127));
    EXPECT_NEAR(output->getValue(), 0.5f, 1e-5f);
  };
  old.setProperty("start", -1, nullptr);
  old.setProperty("end", 101, nullptr);
  expectDropped();
  juce::ValueTree range("RangeMapping");
  range.copyPropertiesFrom(old, nullptr);
  state.removeAllChildren(nullptr);
  state.appendChild(range, nullptr);
  range.setProperty("start", 0, nullptr);
  range.setProperty("end", 100, nullptr);
  expectDropped();
  range.removeProperty("end", nullptr);
  expectDropped();
  range.setProperty("end", "15", nullptr);
  expectDropped();
  range.setProperty("end", 15, nullptr);
  range.setProperty("targetId", "pitchWindow", nullptr);
  expectDropped();
  for (const char* id : {"block1Power", "dynamicGain"}) {
    map.setAdvanced(true);
    EXPECT_FALSE(map.setExpression(id, 11, 40, 65));
    range.setProperty("targetId", id, nullptr);
    expectDropped();
  }
}

TEST(MidiExpressionTest, CopyCapturesHostWriteBeforeTheNextRender) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"cab"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.midiMapper.setAdvanced(true);
  auto* mix = proc.midiMapper.blockParameter("block1Mix");
  ASSERT_NE(mix, nullptr);
  mix->setValueNotifyingHost(0.35f);
  ASSERT_TRUE(proc.copyChainBlock("cab"));
  mix->setValueNotifyingHost(0.75f);
  const auto pasted = proc.pasteChainBlock("left", 1);
  ASSERT_FALSE(pasted.empty());
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto state = proc.getChainState(-1);
  const auto* lane = state["chain"].getArray();
  ASSERT_NE(lane, nullptr);
  ASSERT_GE(lane->size(), 2);
  ASSERT_EQ((*lane)[1]["blockId"].toString(), juce::String(pasted));
  EXPECT_NEAR(static_cast<float>((*lane)[0]["params"]["mix"]), 0.75f, 1e-6f);
  EXPECT_NEAR(static_cast<float>((*lane)[1]["params"]["mix"]), 0.35f, 1e-6f);
}

TEST(MidiExpressionTest, RealAudioFollowsBlockMixAndOutputWithoutMessagePump) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"cab"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc));
  auto& map = proc.midiMapper;
  auto* mix = map.blockParameter("block1Mix");
  ASSERT_NE(mix, nullptr);
  EXPECT_TRUE(mix->isAutomatable());
  EXPECT_TRUE(static_cast<juce::AudioProcessor&>(proc).getParameters().contains(mix));
  mix->setValueNotifyingHost(0.0f);  // disabled, cannot change the chain
  const auto noise = makeNoise(120 * 512, 1234, 0.2f);
  const auto wet = processStereo(proc, noise);
  EXPECT_GT(settledMaxChannelDiff(wet.first, wet.second), 0.01f);
  map.setAdvanced(true);
  ASSERT_TRUE(map.setExpression("block1Mix", 11, 100, 0));
  ASSERT_TRUE(map.setExpression("block1Output", 11, 50, 25));
  ASSERT_TRUE(map.setExpression("block1Input", 11, 50, 60));
  juce::AudioBuffer<float> block(2, 512);
  block.clear();
  auto midi = ccEvent(11, 127);
  proc.processBlock(block, midi);
  const auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["chain"].isArray());
  const auto params = (*state["chain"].getArray())[0]["params"];
  EXPECT_NEAR(static_cast<float>(params["mix"]), 0.0f, 1e-6f);
  EXPECT_NEAR(static_cast<float>(params["inputGain"]), 0.6f, 1e-6f);
  EXPECT_NEAR(static_cast<float>(params["outputGain"]), 0.25f, 1e-6f);
  EXPECT_FALSE(static_cast<bool>(state["canUndo"]));  // no undo entry per controller tick
  const auto dry = processStereo(proc, noise);
  const float gain = juce::Decibels::decibelsToGain(-12.0f);
  float error = 0.0f, peak = 0.0f;
  for (size_t i = 48000; i < dry.first.size(); ++i) {
    peak = std::max(peak, std::abs(dry.second[i]));
    error = std::max(error, std::abs(dry.first[i] - gain * dry.second[i]));
  }
  EXPECT_GT(peak, 0.01f);
  EXPECT_LT(error, 1e-4f);
  // A DAW write must take effect even if it equals an earlier host value.
  mix->setValueNotifyingHost(1.0f);
  const auto wetAgain = processStereo(proc, noise);
  EXPECT_GT(settledMaxChannelDiff(wetAgain.first, dry.first), 0.001f);
}

TEST(MidiExpressionTest, SharedHeadHasOneAddressAndRestoresDoNotReplayOldWrites) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"head", "left"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "head"));
  auto& map = proc.midiMapper;
  map.setAdvanced(true);
  ASSERT_TRUE(map.setExpression("block1Mix", 11, 20, 80));
  ASSERT_TRUE(map.setExpression("rightBlock1Mix", 11, 100, 0));
  ASSERT_TRUE(map.setExpression("rightBlock2Mix", 11, 75, 25));
  map.processMidi(ccEvent(11, 127));
  juce::MemoryBlock session;
  // Host saving without another render drains pending writes.
  proc.getStateInformation(session);
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["chainHead"].isArray());
  EXPECT_NEAR(static_cast<float>((*state["chainHead"].getArray())[0]["params"]["mix"]), 0.8f, 1e-6f);
  EXPECT_NEAR(static_cast<float>((*state["chainRight"].getArray())[0]["params"]["mix"]), 0.25f, 1e-6f);
  auto* mix = map.blockParameter("block1Mix");
  ASSERT_NE(mix, nullptr);
  ASSERT_TRUE(proc.setBlockParam("head", "mix", 0.4));
  mix->setValueNotifyingHost(0.1f);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_NEAR(mix->getValue(), 0.8f, 1e-6f);
  // A stopped host can have a pending edit on either side of the history step.
  mix->setValueNotifyingHost(0.65f);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_NEAR(mix->getValue(), 0.1f, 1e-6f);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_NEAR(mix->getValue(), 0.65f, 1e-6f);
  map.setAdvanced(false);
  proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
  EXPECT_TRUE(map.advancedEnabled());
  EXPECT_NEAR(mix->getValue(), 0.8f, 1e-6f);
  map.processMidi(ccEvent(11, 0));
  EXPECT_NEAR(mix->getValue(), 0.2f, 1e-6f);
  EXPECT_NEAR(map.blockParameter("rightBlock2Mix")->getValue(), 0.75f, 1e-6f);
}

juce::RangedAudioParameter* hostLane(juce::AudioProcessor& proc, const juce::String& id) {
  for (auto* p : proc.getParameters())
    if (auto* lane = dynamic_cast<juce::RangedAudioParameter*>(p); lane && lane->paramID == id)
      return lane;
  return nullptr;
}

TEST(MidiAutomationTest, IndependentLanesDriveRangesAndSwitchesWithoutMidi) {
  TONE3000Processor proc;
  auto& map = proc.midiMapper;
  map.setAdvanced(true);
  map.setChannelFilter(4);
  ASSERT_TRUE(map.setExpression("inputLevel", 11, 80, 20));
  ASSERT_TRUE(map.setCcMapping("outputLevel", 0));
  ASSERT_TRUE(map.setCcMapping("gateEnabled", 127));
  auto* pedal = hostLane(proc, "midiCC11");
  auto* level = hostLane(proc, "midiCC0");
  auto* gate = hostLane(proc, "midiCC127");
  ASSERT_NE(pedal, nullptr);
  ASSERT_NE(level, nullptr);
  ASSERT_NE(gate, nullptr);
  EXPECT_EQ(pedal->getText(pedal->getDefaultValue(), 32), "Off");
  EXPECT_EQ(gate->getVersionHint(), 284);
  EXPECT_FALSE(map.setCcMapping("midiCC0", 11));  // no feedback loops
  auto* input = proc.parameters.getParameter("inputLevel");
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(output, nullptr);
  const bool initial = paramValue(proc, "gateEnabled") > 0.5f;
  map.startLearn("toneBass");
  pedal->setValueNotifyingHost(pedal->getValueForText("0"));
  level->setValueNotifyingHost(level->getValueForText("127"));
  for (int v : {0, 32, 63, 64, 80, 127, 127, 64, 0}) {
    gate->setValueNotifyingHost(gate->convertTo0to1(static_cast<float>(v)));
    map.processMidi({});
  }
  EXPECT_EQ(map.getState()["learnTargetId"].toString(), "toneBass");
  EXPECT_NEAR(input->getValue(), 0.8f, 1e-4f);
  EXPECT_NEAR(output->getValue(), 1.0f, 1e-4f);
  EXPECT_NE(paramValue(proc, "gateEnabled") > 0.5f, initial);
  map.cancelLearn();
  gate->setValueNotifyingHost(1.0f);
  pedal->setValueNotifyingHost(1.0f);
  map.processMidi({});
  EXPECT_EQ(paramValue(proc, "gateEnabled") > 0.5f, initial);
  EXPECT_NEAR(input->getValue(), 0.2f, 1e-4f);
  map.processMidi(ccEvent(11, 0, 1));
  EXPECT_NEAR(input->getValue(), 0.2f, 1e-4f);
  map.processMidi(ccEvent(11, 0, 4));
  EXPECT_NEAR(input->getValue(), 0.8f, 1e-4f);
}

TEST(MidiAutomationTest, StoppedFlushSurvivesRestoreUntilFirstRender) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("outputLevel", 127));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("gateEnabled", 25));
  const float gateBefore = paramValue(proc, "gateEnabled");
  auto* gate = hostLane(proc, "midiCC25");
  ASSERT_NE(gate, nullptr);
  gate->setValueNotifyingHost(1.0f);
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(output, nullptr);
  output->setValueNotifyingHost(0.25f);
  auto* program = hostLane(proc, "midiProgram");
  auto* cc = hostLane(proc, "midiCC127");
  auto* unused = hostLane(proc, "rightBlockPower2");
  ASSERT_NE(program, nullptr);
  ASSERT_NE(cc, nullptr);
  ASSERT_NE(unused, nullptr);
  int recalls = 0;
  proc.midiMapper.onProgramChange = [&](int) { ++recalls; };
  program->setValueNotifyingHost(0.5f);
  cc->setValueNotifyingHost(1.0f);
  unused->setValueNotifyingHost(0.0f);
  EXPECT_EQ(unused->getValue(), unused->getDefaultValue());
  juce::MemoryBlock session;
  proc.getStateInformation(session);
  program->setValueNotifyingHost(0.0f);
  cc->setValueNotifyingHost(0.0f);
  {
    // Model a callback during the restore fade. Neither a restored
    // command nor a fresh host write may land on the outgoing chain.
    const MidiMapper::ScopedAutomationHold hold(proc.midiMapper);
    proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
    proc.midiMapper.processMidi({});
    pumpMessages();
    EXPECT_EQ(recalls, 0);
    EXPECT_EQ(paramValue(proc, "gateEnabled"), gateBefore);
    EXPECT_NEAR(output->getValue(), 0.25f, 1e-4f);
    cc->setValueNotifyingHost(0.5f);
    proc.midiMapper.processMidi({});
    EXPECT_NEAR(output->getValue(), 0.25f, 1e-4f);
  }
  EXPECT_EQ(program->getValue(), 0.5f);
  EXPECT_EQ(cc->getValue(), 0.5f);
  proc.midiMapper.processMidi({});
  pumpMessages();
  EXPECT_EQ(recalls, 1);
  EXPECT_NEAR(output->getValue(), 63.0f / 127.0f, 1e-4f);
  const float gateAfter = paramValue(proc, "gateEnabled");
  EXPECT_NE(gateAfter, gateBefore);
  proc.getStateInformation(session);
  proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
  program->setValueNotifyingHost(0.5f);
  cc->setValueNotifyingHost(1.0f);
  gate->setValueNotifyingHost(1.0f);
  proc.midiMapper.processMidi({});
  pumpMessages();
  EXPECT_EQ(recalls, 1);
  EXPECT_EQ(paramValue(proc, "gateEnabled"), gateAfter);
  EXPECT_EQ(unused->getValue(), unused->getDefaultValue());
}

TEST(MidiAutomationTest, SaveAfterRenderRestoresOnlyUndeliveredHostCommands) {
  TONE3000Processor proc;
  auto& map = proc.midiMapper;
  for (const char* id : {"gateEnabled", "block1Power", "rightBlock2Power", "presetPrevious",
                         "stereoEnabled", "tuner"})
    ASSERT_TRUE(map.setCcMapping(id, 25));
  ASSERT_TRUE(map.setCcMapping("block3Power", 26));
  auto* program = hostLane(proc, "midiProgram");
  auto* cc = hostLane(proc, "midiCC25");
  ASSERT_NE(program, nullptr);
  ASSERT_NE(cc, nullptr);
  std::vector<int> programs, steps;
  std::vector<std::pair<int, bool>> powers;
  int stereo = 0, tuner = 0;
  map.onProgramChange = [&](int n) { programs.push_back(n); };
  map.onBlockPowerToggle = [&](int n, bool right) { powers.emplace_back(n, right); };
  map.onPresetStep = [&](int delta) { steps.push_back(delta); };
  map.onStereoToggle = [&] { ++stereo; };
  map.onTunerToggle = [&] { ++tuner; };
  auto chase = [&] {
    program->setValueNotifyingHost(program->getValueForText("5"));
    cc->setValueNotifyingHost(1.0f);
    map.processMidi({});
  };
  const auto original = paramValue(proc, "gateEnabled");
  chase();
  map.processMidi(ccEvent(26, 127));  // a raw stomp must not cross a project restore
  const auto saved = paramValue(proc, "gateEnabled");
  ASSERT_NE(saved, original);
  for (int pass = 0; pass < 2; ++pass) {
    juce::MemoryBlock session;
    proc.getStateInformation(session);
    {
      const MidiMapper::ScopedAutomationHold hold(map);
      proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
      pumpMessages();
      EXPECT_EQ(programs.size(), static_cast<size_t>(pass));
      EXPECT_EQ(powers.size(), static_cast<size_t>(pass * 2));
    }
    chase();
    pumpMessages();
    EXPECT_EQ(programs, std::vector<int>({5}));
    EXPECT_EQ(steps, std::vector<int>({-1}));
    ASSERT_EQ(powers.size(), 2u);
    EXPECT_EQ(powers[0], std::make_pair(0, false));
    EXPECT_EQ(powers[1], std::make_pair(1, true));
    EXPECT_EQ(stereo, 1);
    EXPECT_EQ(tuner, 1);
    EXPECT_EQ(paramValue(proc, "gateEnabled"), saved);
  }
}

TEST(MidiAutomationTest, SaveFromFirstPowerListenerKeepsOnlyTheSecondToggle) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"first", "second"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc));
  auto& map = proc.midiMapper;
  ASSERT_TRUE(map.setCcMapping("block1Power", 25));
  ASSERT_TRUE(map.setCcMapping("block2Power", 25));
  auto* lane = hostLane(proc, "midiCC25");
  ASSERT_NE(lane, nullptr);
  auto& first = map.powerSlot(false, 0);
  auto& second = map.powerSlot(false, 1);
  pumpMessages();

  struct Save : juce::AudioProcessorParameter::Listener {
    explicit Save(TONE3000Processor& p) : proc(p) {}
    TONE3000Processor& proc;
    juce::MemoryBlock session;
    void parameterValueChanged(int, float) override { proc.getStateInformation(session); }
    void parameterGestureChanged(int, bool) override {}
  } save(proc);
  first.addListener(&save);
  lane->setValueNotifyingHost(1.0f);
  map.processMidi({});
  pumpMessages();
  first.removeListener(&save);
  ASSERT_GT(save.session.getSize(), 0u);
  EXPECT_EQ(first.getValue(), 0.0f);
  EXPECT_EQ(second.getValue(), 0.0f);

  proc.setStateInformation(save.session.getData(), static_cast<int>(save.session.getSize()));
  EXPECT_EQ(first.getValue(), 0.0f);
  EXPECT_EQ(second.getValue(), 1.0f);
  lane->setValueNotifyingHost(1.0f);  // chase the saved CC
  map.processMidi({});
  pumpMessages();
  EXPECT_EQ(first.getValue(), 0.0f);
  EXPECT_EQ(second.getValue(), 0.0f);
}

TEST(MidiAutomationTest, ChasingASavedHighCcDoesNotPressTheSwitchAgain) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("gateEnabled", 25));
  auto* lane = hostLane(proc, "midiCC25");
  ASSERT_NE(lane, nullptr);
  auto write = [&](float v) {
    lane->setValueNotifyingHost(v);
    proc.midiMapper.processMidi({});
  };
  write(1.0f);
  const float saved = paramValue(proc, "gateEnabled");
  juce::MemoryBlock session;
  proc.getStateInformation(session);
  write(0.0f);
  proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
  EXPECT_EQ(lane->getValue(), 1.0f);
  write(1.0f);
  EXPECT_EQ(paramValue(proc, "gateEnabled"), saved);
  write(0.0f);
  write(1.0f);
  EXPECT_NE(paramValue(proc, "gateEnabled"), saved);
}

TEST(MidiAutomationTest, AbsolutePowerFollowsEditsUndoAndStoppedSessionRestore) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"cab"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  auto* left = hostLane(proc, "blockPower1");
  auto* right = hostLane(proc, "rightBlockPower1");
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_TRUE(left->isBoolean());
  EXPECT_TRUE(left->isAutomatable());
  EXPECT_EQ(left->getVersionHint(), 132);
  EXPECT_FALSE(proc.midiMapper.advancedEnabled());
  struct Watch : juce::AudioProcessorParameter::Listener {
    int starts = 0, ends = 0, writes = 0;
    float last = -1.0f;
    void parameterValueChanged(int, float v) override { ++writes; last = v; }
    void parameterGestureChanged(int, bool starting) override { starting ? ++starts : ++ends; }
  } watch;
  left->addListener(&watch);
  EXPECT_TRUE(proc.setBlockParam("cab", "enabled", 0.0));
  EXPECT_EQ(watch.starts, 1);
  EXPECT_EQ(watch.ends, 1);
  EXPECT_EQ(watch.writes, 1);
  EXPECT_EQ(left->getValue(), 0.0f);
  EXPECT_TRUE(proc.undoChain());
  pumpMessages();
  EXPECT_EQ(watch.writes, 2);
  EXPECT_EQ(watch.last, 1.0f);
  EXPECT_TRUE(proc.redoChain());
  pumpMessages();
  EXPECT_EQ(watch.writes, 3);
  EXPECT_EQ(watch.last, 0.0f);
  EXPECT_TRUE(proc.undoChain());
  pumpMessages();
  left->removeListener(&watch);
  EXPECT_EQ(watch.writes, 4);
  EXPECT_EQ(watch.last, 1.0f);
  EXPECT_EQ(watch.starts, 1);
  EXPECT_EQ(watch.ends, 1);
  EXPECT_EQ(left->getValue(), 1.0f);
  juce::AudioBuffer<float> block(2, 512);
  juce::MidiBuffer empty;
  for (int i = 0; i < 2; ++i) {
    block.clear();
    left->setValueNotifyingHost(0.0f);
    proc.processBlock(block, empty);
  }
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(static_cast<bool>((*state["chain"].getArray())[0]["params"]["enabled"]));
  EXPECT_FALSE(static_cast<bool>(state["canUndo"]));
  EXPECT_EQ(right->getValue(), 1.0f);
  const auto revision = proc.getCurrentChainRevision();
  right->setValueNotifyingHost(0.0f);
  EXPECT_NE(proc.getCurrentChainRevision(), revision);
  const auto stopped = proc.getChainState(static_cast<int>(revision));
  ASSERT_TRUE(stopped["chainRight"].isArray());
  EXPECT_FALSE(static_cast<bool>((*stopped["chainRight"].getArray())[0]["params"]["enabled"]));
  juce::MemoryBlock session;
  proc.getStateInformation(session);
  left->setValueNotifyingHost(1.0f);
  proc.setStateInformation(session.getData(), static_cast<int>(session.getSize()));
  EXPECT_EQ(left->getValue(), 0.0f);
  EXPECT_EQ(right->getValue(), 0.0f);
  proc.setStereoMode(false);
  right->setValueNotifyingHost(1.0f);
  proc.setStereoMode(true);
  EXPECT_EQ(right->getValue(), 0.0f);

  ASSERT_TRUE(proc.setBlockParam("cab", "enabled", 1.0));
  auto* second = hostLane(proc, "blockPower2");
  ASSERT_NE(second, nullptr);
  second->setValueNotifyingHost(0.0f);  // ignored while empty
  Watch inserted;
  second->addListener(&inserted);
  EXPECT_FALSE(proc.duplicateChainBlock("cab", "left", 1).empty());
  pumpMessages();
  second->removeListener(&inserted);
  EXPECT_EQ(inserted.writes, 1);
  EXPECT_EQ(inserted.last, 1.0f);
  EXPECT_EQ(inserted.starts, 0);
}

TEST(MidiAutomationTest, InactiveAndSharedPowerPositionsCannotStealAnotherBlock) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);
  seedStereoChains(proc, {"head", "left"}, {"right"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "head"));
  auto* shared = hostLane(proc, "rightBlockPower1");
  auto* second = hostLane(proc, "rightBlockPower2");
  ASSERT_NE(shared, nullptr);
  ASSERT_NE(second, nullptr);
  shared->setValueNotifyingHost(0.0f);
  second->setValueNotifyingHost(0.0f);
  juce::MemoryBlock session;
  proc.getStateInformation(session);
  const auto state = proc.getChainState(-1);
  EXPECT_TRUE(static_cast<bool>((*state["chainHead"].getArray())[0]["params"]["enabled"]));
  EXPECT_FALSE(static_cast<bool>((*state["chainRight"].getArray())[0]["params"]["enabled"]));
  EXPECT_EQ(shared->getValue(), 1.0f);
}

TEST(MidiMapperTest, LastProgramInTheBufferWins) {
  // Program changes need no mapping. Observe the delivery instead of loading
  // real presets (the processor's hook indexes the on-disk list; the
  // PresetManager tests pin that user presets lead that list).
  TONE3000Processor proc;
  std::vector<int> programs;
  proc.midiMapper.onProgramChange = [&programs](int program) { programs.push_back(program); };

  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::programChange(1, 3), 0);
  midi.addEvent(juce::MidiMessage::programChange(1, 5), 0);
  proc.midiMapper.processMidi(midi);
  pumpMessages();

  ASSERT_EQ(programs.size(), 1u);
  EXPECT_EQ(programs[0], 5);
}

}  // namespace
