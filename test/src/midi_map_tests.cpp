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
#include "Processor.h"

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

TEST(MidiMapperTest, ScenePressRecallIsDeferredFilteredAndLastPressWins) {
  TONE3000Processor proc;
  proc.parameters.getParameter("outputLevel")->setValueNotifyingHost(0.35f);
  ASSERT_TRUE(proc.storeScene(0, "Verse"));
  proc.parameters.getParameter("outputLevel")->setValueNotifyingHost(0.65f);
  ASSERT_TRUE(proc.storeScene(3, "Solo"));
  EXPECT_FALSE(proc.midiMapper.setCcMapping("sceneE", 31));
  EXPECT_FALSE(proc.midiMapper.setCcMapping("sceneAA", 31));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("sceneA", 31));
  learn(proc, "sceneD", noteOnEvent(47));
  proc.midiMapper.setChannelFilter(2);
  proc.midiMapper.processMidi(ccEvent(31, 127, 1));
  pumpMessages();
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.65f, 1e-5f);
  proc.midiMapper.processMidi(ccEvent(31, 127, 2));
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.65f, 1e-5f);
  pumpMessages();
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.35f, 1e-5f);
  proc.midiMapper.processMidi(noteOnEvent(47, 2));
  proc.midiMapper.processMidi(ccEvent(31, 0, 2));  // release
  pumpMessages();
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.65f, 1e-5f);
  proc.parameters.getParameter("outputLevel")->setValueNotifyingHost(0.5f);
  proc.midiMapper.processMidi(ccEvent(31, 127, 2));
  proc.midiMapper.processMidi(noteOnEvent(47, 2));
  pumpMessages();
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.65f, 1e-5f);
  proc.midiMapper.processMidi(ccEvent(31, 127, 2));
  proc.midiMapper.restoreFromValueTree({});
  pumpMessages();
  EXPECT_NEAR(paramValue(proc, "outputLevel"), 0.65f, 1e-5f);
}

TEST(MidiMapperTest, SceneAndProgramStayPairedAcrossOverlappingPedalPresses) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  ASSERT_TRUE(mapper.setCcMapping("sceneA", 31));
  ASSERT_TRUE(mapper.setCcMapping("sceneB", 32));
  ASSERT_TRUE(mapper.setCcMapping("presetNext", 26));
  const auto press = [&](int program, int number) {
    juce::MidiBuffer pedal;
    pedal.addEvent(juce::MidiMessage::programChange(1, program), 0);
    if (number >= 0)
      pedal.addEvent(juce::MidiMessage::controllerEvent(1, number, 127), 1);
    mapper.processMidi(pedal);
  };
  int current = -1;
  std::vector<std::pair<int, int>> recalls;
  mapper.onProgramChange = [&](int program) {
    current = program;
    if (program == 1)
      press(2, 32);  // the next buffer arrives while the first program loads
    if (program == 7)
      mapper.processMidi(ccEvent(26, 127));
    return true;
  };
  mapper.onPresetStep = [&](int delta) { current += delta; };
  mapper.onSceneRecall = [&](int index) { recalls.emplace_back(current, index); };
  mapper.processMidi(ccEvent(31, 127));
  press(0, -1);
  pumpMessages();
  EXPECT_EQ(current, 0);
  EXPECT_TRUE(recalls.empty());
  press(6, -1);
  mapper.processMidi(ccEvent(31, 127));
  pumpMessages();
  ASSERT_EQ(recalls.size(), 1u);
  EXPECT_EQ(recalls.front(), std::make_pair(6, 0));
  recalls.clear();
  press(3, 31);
  mapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  EXPECT_EQ(current, 4);
  EXPECT_TRUE(recalls.empty());
  mapper.processMidi(ccEvent(26, 127));
  mapper.processMidi(ccEvent(31, 127));
  pumpMessages();
  ASSERT_EQ(recalls.size(), 1u);
  EXPECT_EQ(recalls.front(), std::make_pair(5, 0));
  recalls.clear();
  mapper.processMidi(ccEvent(26, 127));
  press(7, 31);  // Discard the earlier step. A new one arrives during the load.
  pumpMessages();
  EXPECT_EQ(current, 8);
  EXPECT_TRUE(recalls.empty());
  press(1, 31);
  pumpMessages();
  ASSERT_EQ(recalls.size(), 1u);
  EXPECT_EQ(recalls.front(), std::make_pair(2, 1));
  press(3, 31);
  press(4, -1);
  pumpMessages();
  EXPECT_EQ(current, 4);
  EXPECT_EQ(recalls.size(), 1u);
  press(5, 32);
  mapper.restoreFromValueTree({});
  pumpMessages();
  EXPECT_EQ(current, 4);
  EXPECT_EQ(recalls.size(), 1u);
}

TEST(MidiMapperTest, RejectedProgramKeepsThePreviousStep) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  ASSERT_TRUE(mapper.setCcMapping("presetNext", 26));
  int steps = 0;
  mapper.onPresetStep = [&](int delta) { steps += delta; };
  mapper.onProgramChange = [](int) { return false; };
  auto midi = ccEvent(26, 127);
  midi.addEvent(juce::MidiMessage::programChange(1, 127), 1);
  mapper.processMidi(midi);
  pumpMessages();
  EXPECT_EQ(steps, 1);
}

TEST(MidiMapperTest, ProgramChangeDeliversProgramNumber) {
  // Program changes need no mapping. Observe the delivery instead of loading
  // real presets (the processor's hook indexes the on-disk list; the
  // PresetManager tests pin that user presets lead that list).
  TONE3000Processor proc;
  std::vector<int> programs;
  proc.midiMapper.onProgramChange = [&programs](int program) {
    programs.push_back(program);
    return true;
  };

  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::programChange(1, 5), 0);
  proc.midiMapper.processMidi(midi);
  pumpMessages();

  ASSERT_EQ(programs.size(), 1u);
  EXPECT_EQ(programs[0], 5);
}

}  // namespace
