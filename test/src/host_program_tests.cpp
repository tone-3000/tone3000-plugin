// Host program API tests (MIDI program changes in VST3 hosts).
//
// VST3 hosts never deliver program changes as MIDI: the only route is the
// wrapper's program parameter, which JUCE creates only when
// getNumPrograms() > 1, landing host selections in setCurrentProgram. These
// tests pin the contract the wrappers consume (GitHub issue #38: program
// changes working standalone but not in the DAW):
//
//   - the program count is a constant above 1, no matter how the preset
//     list changes (a live count would disable the VST3 mechanism outright
//     for users with fewer than two presets, and leave hosts stale),
//   - setCurrentProgram loads presets by list-order index, the same index
//     MidiMapper's raw-MIDI PC path uses, so PC n means the same tone in
//     every plugin format,
//   - re-selecting the already-active program is a no-op (hosts echo the
//     program parameter after every change; a reload would wipe knob tweaks),
//     while selecting program 0 with *nothing* active still loads (the guard
//     is identity-based, not index-based),
//   - empty program slots and out-of-range indexes are ignored,
//   - setCurrentProgram from a non-message thread defers to the message
//     thread (preset loads are heavyweight, lock-taking work),
//   - getCurrentProgram tracks the active preset through list reorders,
//     deletes and reset-to-default,
//   - program names follow the list (and its renames); slots past the end
//     read "(empty)",
//   - preset changes raise audioProcessorChanged with programChanged, the
//     hook host wrappers use to sync their program parameter/menus,
//   - a state restore raises it too, except under the AU wrapper.
//
// The processor's preset store is re-rooted into a temp dir per test
// (setPresetStoreForTesting), so nothing touches the user's preset folder.
#include "Processor.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <limits>
#include <thread>

namespace {

// Deliver pending AsyncUpdater callbacks (deferred program applies).
void pumpMessages(int ms = 20) {
  juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

// Fresh temp preset root per test, deleted on destruction.
struct TempPresetDir {
  TempPresetDir()
      : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                .getChildFile("t3k-host-program-tests-" + juce::Uuid().toString())) {
    dir.createDirectory();
  }
  ~TempPresetDir() { dir.deleteRecursively(); }
  juce::File dir;
};

float toneBass(TONE3000Processor& proc) {
  return proc.parameters.getRawParameterValue("toneBass")->load();
}

void setToneBass(TONE3000Processor& proc, float value) {
  auto* p = proc.parameters.getParameter("toneBass");
  ASSERT_NE(p, nullptr);
  p->setValueNotifyingHost(p->convertTo0to1(value));
}

// Save the current state as a user preset with toneBass at `bass`, so each
// preset's load is observable on the faceplate. Returns the preset id.
// Saving makes the preset active (same as the plugin's save popover).
juce::String savePresetWithBass(TONE3000Processor& proc, const juce::String& name, float bass) {
  setToneBass(proc, bass);
  const juce::var saved = proc.savePreset(name);
  EXPECT_TRUE(saved.isObject()) << "savePreset failed for " << name;
  return saved["id"].toString();
}

TEST(HostProgramTest, ProgramCountIsConstantAndAboveOne) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  // > 1 is the exact gate JUCE's VST3 wrapper applies before creating the
  // program parameter hosts map MIDI program changes onto; returning 1 here
  // leaves PC dead in every VST3 host. 128 covers the MIDI PC range.
  EXPECT_EQ(proc.getNumPrograms(), 128);
  ASSERT_GT(proc.getNumPrograms(), 1);

  // The wrapper sizes its program parameter once at construction, so the
  // count must not follow the (user-editable) preset list.
  const juce::String id = savePresetWithBass(proc, "Alpha", 1.0f);
  EXPECT_EQ(proc.getNumPrograms(), 128);
  EXPECT_TRUE(proc.deletePreset(id));
  EXPECT_EQ(proc.getNumPrograms(), 128);
}

TEST(HostProgramTest, SetCurrentProgramLoadsPresetsInListOrder) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  // User presets sort by name: Alpha = program 0, Beta = program 1. The
  // same order MidiMapper's PC path and the preset browser use.
  savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);  // active, program 1

  proc.setCurrentProgram(0);
  EXPECT_NEAR(toneBass(proc), 1.0f, 0.01f);
  EXPECT_EQ(proc.getCurrentProgram(), 0);

  proc.setCurrentProgram(1);
  EXPECT_NEAR(toneBass(proc), 9.0f, 0.01f);
  EXPECT_EQ(proc.getCurrentProgram(), 1);
}

TEST(HostProgramTest, ReselectingActiveProgramDoesNotReload) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);  // active, program 1

  // Hosts echo the program parameter back after every change and on session
  // restore; that echo must not reload the preset over live knob tweaks.
  setToneBass(proc, 3.0f);
  proc.setCurrentProgram(1);
  EXPECT_NEAR(toneBass(proc), 3.0f, 0.01f) << "echo of the active program reloaded the preset";

  // But the guard is preset-identity, not index: with nothing active,
  // program 0 must load even though getCurrentProgram() already reads 0.
  ASSERT_TRUE(proc.resetToDefault());
  ASSERT_EQ(proc.getCurrentProgram(), 0);
  proc.setCurrentProgram(0);
  EXPECT_NEAR(toneBass(proc), 1.0f, 0.01f) << "program 0 must load when no preset is active";
}

TEST(HostProgramTest, EmptySlotsAndOutOfRangeProgramsAreIgnored) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);  // active, program 1

  // In range but past the list end (a controller sending PC 6 with two
  // presets), and outside the program range entirely.
  for (const int program : {5, 127, -1, 128, 1000}) {
    proc.setCurrentProgram(program);
    EXPECT_NEAR(toneBass(proc), 9.0f, 0.01f) << "program " << program << " changed the state";
    EXPECT_EQ(proc.getCurrentProgram(), 1) << "program " << program << " moved the active preset";
  }
}

TEST(HostProgramTest, SetCurrentProgramDefersOffTheMessageThread) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);  // active, program 1

  // Preset loads take the chain lock and touch the undo history: a host
  // calling from another thread must not run that inline.
  std::thread worker([&proc] { proc.setCurrentProgram(0); });
  worker.join();
  EXPECT_NEAR(toneBass(proc), 9.0f, 0.01f) << "program applied off the message thread";

  pumpMessages();
  EXPECT_NEAR(toneBass(proc), 1.0f, 0.01f);
  EXPECT_EQ(proc.getCurrentProgram(), 0);
}

TEST(HostProgramTest, CurrentProgramTracksListOrderAndReset) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  const juce::String alpha = savePresetWithBass(proc, "Alpha", 1.0f);
  EXPECT_EQ(proc.getCurrentProgram(), 0);  // active Alpha at index 0

  const juce::String zulu = savePresetWithBass(proc, "Zulu", 9.0f);
  EXPECT_EQ(proc.getCurrentProgram(), 1);  // active Zulu after Alpha

  // Program numbers follow the user-facing list order, so a reorder moves
  // the active preset's program index with it.
  ASSERT_TRUE(proc.movePreset(zulu, -1));
  EXPECT_EQ(proc.getCurrentProgram(), 0);

  // Deleting the other preset keeps Zulu at index 0.
  ASSERT_TRUE(proc.deletePreset(alpha));
  EXPECT_EQ(proc.getCurrentProgram(), 0);

  // No active preset falls back to 0 (the API must return a valid index).
  ASSERT_TRUE(proc.resetToDefault());
  EXPECT_EQ(proc.getCurrentProgram(), 0);
}

TEST(HostProgramTest, ProgramNamesFollowTheListAndItsRenames) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  const juce::String alpha = savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);

  EXPECT_EQ(proc.getProgramName(0), juce::String("Alpha"));
  EXPECT_EQ(proc.getProgramName(1), juce::String("Beta"));
  EXPECT_EQ(proc.getProgramName(2), juce::String("(empty)"));
  EXPECT_EQ(proc.getProgramName(127), juce::String("(empty)"));

  // Host-side program renaming isn't supported; the call must be inert.
  proc.changeProgramName(0, "Hacked");
  EXPECT_EQ(proc.getProgramName(0), juce::String("Alpha"));

  // A rename re-sorts the section (name order), and the name snapshot the
  // menu queries go through must refresh immediately, not on its TTL.
  ASSERT_TRUE(proc.renamePreset(alpha, "Zulu"));
  EXPECT_EQ(proc.getProgramName(0), juce::String("Beta"));
  EXPECT_EQ(proc.getProgramName(1), juce::String("Zulu"));
}

TEST(HostProgramTest, RawMidiProgramChangeMatchesHostProgramIndexing) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  savePresetWithBass(proc, "Alpha", 1.0f);
  savePresetWithBass(proc, "Beta", 9.0f);  // active, program 1

  // The raw-MIDI route (Standalone/AU/LV2/CLAP): PC 0 through MidiMapper
  // must land on the same preset as host program 0, end to end.
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::programChange(1, 0), 0);
  proc.midiMapper.processMidi(midi);
  pumpMessages();

  EXPECT_NEAR(toneBass(proc), 1.0f, 0.01f);
  EXPECT_EQ(proc.getCurrentProgram(), 0);
}

TEST(HostProgramTest, PresetChangesRaiseProgramChangedForHosts) {
  // updateHostDisplay(programChanged) is the hook plugin wrappers use to
  // sync their program parameter and menus; every path that moves the
  // active preset or the list order must raise it.
  struct Recorder final : juce::AudioProcessorListener {
    int programChanges = 0;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor*,
                               const juce::AudioProcessorListener::ChangeDetails& details) override {
      if (details.programChanged)
        ++programChanges;
    }
  };

  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);

  const juce::String alpha = savePresetWithBass(proc, "Alpha", 1.0f);
  const juce::String beta = savePresetWithBass(proc, "Beta", 9.0f);

  Recorder recorder;
  proc.addListener(&recorder);

  proc.setCurrentProgram(0);  // loads Alpha
  EXPECT_EQ(recorder.programChanges, 1);

  ASSERT_TRUE(proc.movePreset(alpha, 1));  // reorder shifts program numbers
  EXPECT_EQ(recorder.programChanges, 2);

  ASSERT_TRUE(proc.deletePreset(beta));  // later slots shift down
  EXPECT_EQ(recorder.programChanges, 3);

  ASSERT_TRUE(proc.resetToDefault());  // active cleared, index falls back
  EXPECT_EQ(recorder.programChanges, 4);

  proc.removeListener(&recorder);
}

juce::MemoryBlock frameSession(const juce::ValueTree& state) {
  juce::MemoryOutputStream out;
  out.write("T3KB", 4);
  state.writeToStream(out);
  return out.getMemoryBlock();
}

TEST(HostProgramTest, RejectedStatePreservesTheCurrentRigAndUndoHistory) {
  TempPresetDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  setToneBass(proc, 2.0f);
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ASSERT_GT(saved.getSize(), 4u);
  auto tree = juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                             saved.getSize() - 4);
  const auto snapshot = tree.getChildWithName("ChainSnapshot");
  ASSERT_TRUE(snapshot.isValid());

  savePresetWithBass(proc, "Current", 8.0f);
  proc.setStereoMode(true);
  proc.setInputMode(TONE3000Processor::InputMode::Right);
  proc.midiMapper.setChannelFilter(7);
  juce::MemoryBlock before;
  proc.getStateInformation(before);
  const auto reject = [&](const char* reason, const juce::MemoryBlock& bytes) {
    SCOPED_TRACE(reason);
    EXPECT_FALSE(proc.trySetStateInformation(bytes.getData(), bytes.getSize()));
    juce::MemoryBlock after;
    proc.getStateInformation(after);
    EXPECT_EQ(before, after);
  };

  reject("empty", {});
  reject("garbage", juce::MemoryBlock("junk!", 5));
  reject("magic only", juce::MemoryBlock(saved.getData(), 4));
  // JUCE still returns a well-formed looking tree without the last byte.
  reject("missing final child count", juce::MemoryBlock(saved.getData(), saved.getSize() - 1));
  auto badCount = saved;
  auto* last = static_cast<juce::uint8*>(badCount.getData()) + badCount.getSize() - 1;
  ASSERT_EQ(*last, 0);
  *last = 0x81;
  badCount.append("\x01", 1);
  reject("negative final child count", badCount);
  // A child is declared but its name is empty. Padding alone is legal.
  auto missingChild = saved;
  missingChild.setSize(saved.getSize() - 1);
  missingChild.append("\x01\x01\x00", 3);
  reject("unnamed final child", missingChild);
  juce::ValueTree preset("T3KPreset");
  preset.appendChild(snapshot.createCopy(), nullptr);
  reject("legacy preset, same magic", frameSession(preset));
  auto routed = tree.createCopy();
  auto lanes = routed.getChildWithName("ChainSnapshot");
  lanes.setProperty("stereoEnabled", true, nullptr);
  lanes.setProperty("branched", true, nullptr);
  lanes.setProperty("branchSide", "left", nullptr);
  lanes.setProperty("merged", true, nullptr);
  lanes.setProperty("mergeSide", "left", nullptr);
  lanes.appendChild(juce::ValueTree("HeadChainBlocks"), nullptr);
  lanes.appendChild(juce::ValueTree("TailChainBlocks"), nullptr);
  for (const char* name : {"ChainBlocks", "RightChainBlocks", "HeadChainBlocks", "TailChainBlocks"}) {
    const auto lane = lanes.getChildWithName(name);
    ASSERT_TRUE(lane.isValid());
    lanes.removeChild(lane, nullptr);
    reject(name, frameSession(routed));
    lanes.appendChild(lane, nullptr);
  }
  // A writer may choose an older compatible schema for a simple rig.
  // ProcessorTest separately checks the first unsupported version.
  tree.setProperty("schemaVersion", std::numeric_limits<int>::max(), nullptr);
  reject("future schema", frameSession(tree));
  tree.setProperty("schemaVersion", "1.0", nullptr);
  reject("malformed schema", frameSession(tree));
  tree.removeProperty("schemaVersion", nullptr);
  tree.removeChild(snapshot, nullptr);
  reject("missing snapshot", frameSession(tree));
  EXPECT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.isStereoMode());

  // The same routing with all its containers present can have empty lanes.
  const auto complete = frameSession(routed);
  EXPECT_TRUE(proc.trySetStateInformation(complete.getData(), complete.getSize()));
  EXPECT_TRUE(proc.isStereoMode());
}

TEST(HostProgramTest, OnlyAnAcceptedSessionClearsOlderProgramSelections) {
  for (bool rawMidi : {false, true}) {
    SCOPED_TRACE(rawMidi ? "MIDI Program Change" : "deferred host program");
    TempPresetDir tmp;
    TONE3000Processor proc;
    proc.setPresetStoreForTesting(tmp.dir);
    savePresetWithBass(proc, "Alpha", 1.0f);
    savePresetWithBass(proc, "Beta", 9.0f);
    juce::MemoryBlock saved;
    proc.getStateInformation(saved);

    const auto queueAlpha = [&] {
      if (rawMidi) {
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::programChange(1, 0), 0);
        proc.midiMapper.processMidi(midi);
      } else {
        std::thread worker([&] { proc.setCurrentProgram(0); });
        worker.join();
      }
    };

    queueAlpha();
    ASSERT_TRUE(proc.trySetStateInformation(saved.getData(), saved.getSize()));
    pumpMessages();
    EXPECT_EQ(proc.getCurrentProgram(), 1);
    EXPECT_NEAR(toneBass(proc), 9.0f, 0.01f);

    queueAlpha();
    ASSERT_FALSE(proc.trySetStateInformation(saved.getData(), saved.getSize() - 1));
    pumpMessages();
    EXPECT_EQ(proc.getCurrentProgram(), 0);
    EXPECT_NEAR(toneBass(proc), 1.0f, 0.01f);
  }
}

TEST(HostProgramTest, CheckedRestoreAcceptsCurrentAndLegacySessions) {
  TONE3000Processor proc;
  setToneBass(proc, 2.0f);
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  setToneBass(proc, 8.0f);
  ASSERT_TRUE(proc.trySetStateInformation(saved.getData(), saved.getSize()));
  EXPECT_NEAR(toneBass(proc), 2.0f, 0.01f);

  auto tree = juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                             saved.getSize() - 4);
  tree.removeProperty("schemaVersion", nullptr);
  tree.removeChild(tree.getChildWithName("MidiMappings"), nullptr);
  auto mono = tree.getChildWithName("ChainSnapshot");
  mono.removeChild(mono.getChildWithName("RightChainBlocks"), nullptr);
  mono.getChildWithName("ChainBlocks").removeAllChildren(nullptr);
  auto legacy = frameSession(tree);
  legacy.append("\0\0", 2);  // A host can pad its state chunk.
  setToneBass(proc, 4.0f);
  ASSERT_TRUE(proc.trySetStateInformation(legacy.getData(), legacy.getSize()));
  EXPECT_NEAR(toneBass(proc), 2.0f, 0.01f);
}

TEST(HostProgramTest, StateRestoreTellsEveryHostButAnAudioUnitOne) {
  // A restored state raises programChanged so hosts re-read every value
  // (CLAP has no other way to learn of it). The AU wrapper is the exception:
  // its host is the one restoring, and the notification would reach it as
  // property changes from inside its own ClassInfo set, which Logic can
  // crash on while a project loads (issue #278).
  struct Recorder final : juce::AudioProcessorListener {
    int programChanges = 0;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor*,
                               const juce::AudioProcessorListener::ChangeDetails& details) override {
      if (details.programChanged)
        ++programChanges;
    }
  };

  const auto changesOnRestore = [](juce::AudioProcessor::WrapperType wrapper) {
    juce::AudioProcessor::setTypeOfNextNewPlugin(wrapper);
    TONE3000Processor proc;
    juce::AudioProcessor::setTypeOfNextNewPlugin(juce::AudioProcessor::wrapperType_Undefined);

    juce::MemoryBlock state;
    proc.getStateInformation(state);

    Recorder recorder;
    proc.addListener(&recorder);
    proc.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    proc.removeListener(&recorder);
    return recorder.programChanges;
  };

  EXPECT_EQ(changesOnRestore(juce::AudioProcessor::wrapperType_AudioUnit), 0);
  EXPECT_EQ(changesOnRestore(juce::AudioProcessor::wrapperType_VST3), 1);
  EXPECT_EQ(changesOnRestore(juce::AudioProcessor::wrapperType_Undefined), 1);  // CLAP
}

}  // namespace
