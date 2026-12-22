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
//   - model prev/next targets deliver step deltas once per stomp, and only
//     to an editor that is open at the time,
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

TEST(MidiMapperTest, ModelStepTargetsDeliverOncePerStomp) {
  TONE3000Processor proc;
  std::vector<int> deltas;
  proc.midiMapper.setModelStepHandler([&deltas](int delta) { deltas.push_back(delta); });

  // Learning captures the press and steps nothing.
  learn(proc, "modelNext", ccEvent(26, 127));
  learn(proc, "modelPrevious", noteOnEvent(40));
  EXPECT_TRUE(deltas.empty());

  // A momentary switch: the release is not a second step.
  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  proc.midiMapper.processMidi(ccEvent(26, 0));
  pumpMessages();
  EXPECT_EQ(deltas, std::vector<int>({1}));

  // A note steps on note-on alone.
  proc.midiMapper.processMidi(noteOnEvent(40));
  juce::MidiBuffer noteOff;
  noteOff.addEvent(juce::MidiMessage::noteOff(1, 40), 0);
  proc.midiMapper.processMidi(noteOff);
  pumpMessages();
  EXPECT_EQ(deltas, std::vector<int>({1, -1}));

  // Presses that land before the async hop arrive as one net step, and
  // opposite ones cancel out.
  deltas.clear();
  for (int press = 0; press < 3; ++press) {
    proc.midiMapper.processMidi(ccEvent(26, 127));
    proc.midiMapper.processMidi(ccEvent(26, 0));
  }
  pumpMessages();
  EXPECT_EQ(deltas, std::vector<int>({3}));
  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.processMidi(noteOnEvent(40));
  pumpMessages();
  EXPECT_EQ(deltas, std::vector<int>({3}));
}

TEST(MidiMapperTest, ModelStepRespectsChannelRemovalAndState) {
  TONE3000Processor proc;
  int steps = 0;
  proc.midiMapper.setModelStepHandler([&steps](int delta) { steps += delta; });
  ASSERT_TRUE(proc.midiMapper.setCcMapping("modelNext", 26));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("modelPrevious", 27));

  proc.midiMapper.setChannelFilter(2);
  proc.midiMapper.processMidi(ccEvent(26, 127, /*channel=*/1));
  pumpMessages();
  EXPECT_EQ(steps, 0) << "another channel";
  proc.midiMapper.processMidi(ccEvent(26, 127, /*channel=*/2));
  pumpMessages();
  EXPECT_EQ(steps, 1);

  // The mapping travels with the session.
  TONE3000Processor restored;
  int restoredSteps = 0;
  restored.midiMapper.setModelStepHandler([&restoredSteps](int delta) { restoredSteps += delta; });
  restored.midiMapper.restoreFromValueTree(proc.midiMapper.toValueTree());
  restored.midiMapper.processMidi(ccEvent(27, 127, /*channel=*/2));
  pumpMessages();
  EXPECT_EQ(restoredSteps, -1);

  ASSERT_TRUE(proc.midiMapper.removeMapping("modelNext"));
  proc.midiMapper.processMidi(ccEvent(26, 127, /*channel=*/2));
  pumpMessages();
  EXPECT_EQ(steps, 1) << "removed";
}

TEST(MidiMapperTest, ModelStepsWithoutAnEditorAreDropped) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("modelNext", 26));

  // No editor has set the hook: a later one must not receive this press.
  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  std::vector<int> deltas;
  proc.midiMapper.setModelStepHandler([&deltas](int delta) { deltas.push_back(delta); });
  pumpMessages();
  EXPECT_TRUE(deltas.empty());
  proc.midiMapper.processMidi(ccEvent(26, 0));
  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  EXPECT_EQ(deltas, std::vector<int>({1}));
}

// A step waits for the message thread. These press without pumping, then
// change what the step was for before it is delivered.
TEST(MidiMapperTest, PendingModelStepDoesNotReachTheNextEditor) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("modelNext", 26));
  pumpMessages();
  int first = 0, second = 0;
  proc.midiMapper.setModelStepHandler([&first](int delta) { first += delta; });

  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.setModelStepHandler(nullptr);
  proc.midiMapper.setModelStepHandler([&second](int delta) { second += delta; });
  pumpMessages();
  EXPECT_EQ(first, 0);
  EXPECT_EQ(second, 0) << "pressed for the editor that closed";

  // Pressed with no editor open, delivered after one attaches.
  proc.midiMapper.setModelStepHandler(nullptr);
  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.setModelStepHandler([&second](int delta) { second += delta; });
  pumpMessages();
  EXPECT_EQ(second, 0) << "pressed while no editor was open";

  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  EXPECT_EQ(second, 1) << "its own presses still arrive";
}

TEST(MidiMapperTest, PendingModelStepDoesNotCrossAStateRestore) {
  TONE3000Processor proc;
  ASSERT_TRUE(proc.midiMapper.setCcMapping("modelNext", 26));
  pumpMessages();
  int steps = 0;
  proc.midiMapper.setModelStepHandler([&steps](int delta) { steps += delta; });

  const auto state = proc.midiMapper.toValueTree();
  proc.midiMapper.processMidi(ccEvent(26, 127));
  proc.midiMapper.restoreFromValueTree(state);
  pumpMessages();
  EXPECT_EQ(steps, 0) << "pressed in the previous session";

  proc.midiMapper.processMidi(ccEvent(26, 127));
  pumpMessages();
  EXPECT_EQ(steps, 1);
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

TEST(MidiMapperTest, ProgramChangeDeliversProgramNumber) {
  // Program changes need no mapping. Observe the delivery instead of loading
  // real presets (the processor's hook indexes the on-disk list; the
  // PresetManager tests pin that user presets lead that list).
  TONE3000Processor proc;
  std::vector<int> programs;
  proc.midiMapper.onProgramChange = [&programs](int program) { programs.push_back(program); };

  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::programChange(1, 5), 0);
  proc.midiMapper.processMidi(midi);
  pumpMessages();

  ASSERT_EQ(programs.size(), 1u);
  EXPECT_EQ(programs[0], 5);
}

}  // namespace
