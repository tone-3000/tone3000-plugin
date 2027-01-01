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
//   - recorder commands fire on presses and expose no clear target,
//   - program changes deliver their program number unmapped.
//
// The mapper defers non-parameter work to the message thread via
// AsyncUpdater, so these tests pump the dispatch loop (the test target
// builds with JUCE_MODAL_LOOPS_PERMITTED=1 for runDispatchLoopUntil).
#include "Processor.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <thread>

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

TEST(MidiMapperTest, RecorderCcRequiresAFreshPressAfterLearnAndTracksChannelsSeparately) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  int starts = 0;
  mapper.setRecorderCallbacks([&] { ++starts; }, {});
  learn(proc, "recorderStart", ccEvent(24, 127));
  mapper.processMidi(ccEvent(24, 100));  // still holding the pedal used for Learn
  mapper.processMidi(ccEvent(24, 100));  // repeated samples during a sweep
  mapper.processMidi(ccEvent(24, 127));  // even a return to the learned value
  mapper.processMidi(ccEvent(24, 63));
  mapper.processMidi(ccEvent(24, 0));
  pumpMessages();
  EXPECT_EQ(starts, 0);

  mapper.processMidi(ccEvent(24, 64));
  pumpMessages();
  EXPECT_EQ(starts, 1);
  mapper.processMidi(ccEvent(24, 127));
  mapper.processMidi(ccEvent(24, 0, 2));  // channel 1 is still held
  mapper.processMidi(ccEvent(24, 80));
  pumpMessages();
  EXPECT_EQ(starts, 1);
  mapper.processMidi(ccEvent(24, 127, 2));
  pumpMessages();
  EXPECT_EQ(starts, 2);
  mapper.processMidi(ccEvent(24, 0));
  mapper.processMidi(ccEvent(24, 127));
  pumpMessages();
  EXPECT_EQ(starts, 3);
}

TEST(MidiMapperTest, RecorderAcceptsAFootswitchThatNeverSendsARelease) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  int starts = 0;
  mapper.setRecorderCallbacks([&] { ++starts; }, {});
  learn(proc, "recorderStart", ccEvent(24, 127));
  EXPECT_EQ(starts, 0) << "the press that taught the mapping is not a command";
  for (int press = 1; press <= 3; ++press) {
    mapper.processMidi(ccEvent(24, 127));
    pumpMessages();
    EXPECT_EQ(starts, press);
  }
}

TEST(MidiMapperTest, RestoredRecorderCommandsRunOnceInPressOrderOnTheMessageThread) {
  juce::MemoryBlock state;
  {
    TONE3000Processor proc;
    proc.midiMapper.setChannelFilter(3);
    ASSERT_TRUE(proc.midiMapper.setCcMapping("recorderStart", 25));
    proc.midiMapper.startLearn("recorderSave");
    proc.midiMapper.processMidi(noteOnEvent(50, 1));  // filtered during Learn
    proc.midiMapper.processMidi(noteOnEvent(51, 3));
    pumpMessages();
    proc.getStateInformation(state);
  }

  TONE3000Processor restored;
  restored.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  auto& mapper = restored.midiMapper;
  std::vector<std::string> actions;
  const auto receive = [&](const char* command) {
    EXPECT_TRUE(juce::MessageManager::getInstance()->isThisTheMessageThread());
    actions.emplace_back(command);
  };
  mapper.setRecorderCallbacks([&] { receive("start"); }, [&] { receive("save"); });
  mapper.processMidi(ccEvent(25, 127, 1));
  mapper.processMidi(noteOnEvent(51, 1));
  juce::MidiBuffer releases;
  releases.addEvent(juce::MidiMessage::noteOff(3, 51), 0);
  releases.addEvent(juce::MidiMessage::noteOn(3, 51, static_cast<juce::uint8>(0)), 1);
  mapper.processMidi(releases);
  pumpMessages();
  EXPECT_TRUE(actions.empty());

  const auto press = ccEvent(25, 127, 3);
  const auto save = noteOnEvent(51, 3);
  std::thread audio([&] {
    mapper.processMidi(save);
    mapper.processMidi(save);
    mapper.processMidi(press);
  });
  audio.join();
  EXPECT_TRUE(actions.empty()) << "the audio callback must only enqueue requests";
  pumpMessages();
  EXPECT_EQ(actions, (std::vector<std::string>{"save", "start"}));

  actions.clear();
  mapper.processMidi(ccEvent(25, 0, 3));
  mapper.processMidi(press);
  mapper.processMidi(save);
  pumpMessages();
  EXPECT_EQ(actions, (std::vector<std::string>{"start", "save"}));
}

TEST(MidiMapperTest, OfflineMidiAutomatesParametersWithoutOperatingTheLiveRecorder) {
  TONE3000Processor proc;
  proc.setPlayConfigDetails(2, 2, 48000, 256);
  proc.prepareToPlay(48000, 256);
  auto& mapper = proc.midiMapper;
  ASSERT_TRUE(mapper.setCcMapping("recorderStart", 25));
  ASSERT_TRUE(mapper.setCcMapping("inputLevel", 25));
  learn(proc, "recorderSave", noteOnEvent(51));
  mapper.setRecorderCallbacks([&] { EXPECT_TRUE(proc.recorder.start(15).wasOk()); },
                              [&] { EXPECT_NE(proc.freezeRecording(), nullptr); });
  juce::AudioBuffer<float> audio(2, 256);
  const auto render = [&](juce::MidiBuffer midi, bool offline) {
    audio.clear();
    proc.setNonRealtime(offline);
    proc.processBlock(audio, midi);
    proc.setNonRealtime(false);  // An offline command could still be waiting for delivery.
    pumpMessages();
  };
  render(ccEvent(25, 100), true);
  EXPECT_FALSE(proc.recorder.recording());
  EXPECT_NEAR(proc.parameters.getParameter("inputLevel")->getValue(), 100.0f / 127, 0.001f);
  // A different high value is a fresh press only if the bounce left no held CC.
  render(ccEvent(25, 127), false);
  ASSERT_TRUE(proc.recorder.recording());
  render({}, false);
  const int elapsed = proc.recorder.milliseconds();
  ASSERT_GT(elapsed, 0);
  render(noteOnEvent(51), true);
  EXPECT_TRUE(proc.recorder.recording());
  EXPECT_EQ(proc.recorder.milliseconds(), elapsed);
  render(noteOnEvent(51), false);
  EXPECT_FALSE(proc.recorder.recording());
}

TEST(MidiMapperTest, RecorderRequestsCannotLeakAcrossEditorsOrProjectRestores) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  ASSERT_TRUE(mapper.setCcMapping("recorderStart", 25));
  const auto map = mapper.toValueTree();
  int starts = 0;
  mapper.setRecorderCallbacks([&] { ++starts; }, {});
  mapper.processMidi(ccEvent(25, 127));
  mapper.setRecorderCallbacks({}, {});
  mapper.processMidi(ccEvent(25, 0));
  mapper.processMidi(ccEvent(25, 127));
  mapper.setRecorderCallbacks([&] { ++starts; }, {});
  pumpMessages();
  EXPECT_EQ(starts, 0);

  mapper.processMidi(ccEvent(25, 0));
  mapper.processMidi(ccEvent(25, 127));
  mapper.startLearn("recorderStart");
  mapper.processMidi(noteOnEvent(50));
  mapper.restoreFromValueTree(map);
  pumpMessages();
  EXPECT_EQ(starts, 0);
  mapper.processMidi(ccEvent(25, 127));
  pumpMessages();
  EXPECT_EQ(starts, 1) << "restore discards pending Learn and resets held controls";
}

TEST(MidiMapperTest, InvalidRecorderMappingsCannotBecomeCommands) {
  TONE3000Processor proc;
  auto& mapper = proc.midiMapper;
  EXPECT_FALSE(mapper.setCcMapping("recorderClear", 12));
  EXPECT_FALSE(mapper.setCcMapping("recorderSave", 128));
  mapper.startLearn("recorderClear");
  EXPECT_TRUE(mapper.getState()["learnTargetId"].toString().isEmpty());

  juce::ValueTree tree("MidiMappings");
  const auto add = [&](const char* source, const juce::var& number) {
    juce::ValueTree child("Mapping");
    child.setProperty("targetId", "recorderSave", nullptr);
    child.setProperty("source", source, nullptr);
    child.setProperty("number", number, nullptr);
    tree.appendChild(child, nullptr);
  };
  add("bad", 10);
  add("note", -1);
  add("cc", 128);
  add("cc", "27x");
  add("cc", 27);
  add("note", 45);
  mapper.restoreFromValueTree(tree);
  const auto restored = mapper.toValueTree();
  ASSERT_EQ(restored.getNumChildren(), 1);
  EXPECT_EQ(static_cast<int>(restored.getChild(0).getProperty("number")), 27);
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
