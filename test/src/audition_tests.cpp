// Audition tests
//
// beginAudition / commitAudition / cancelAudition (the tone browser's play
// button): a tone plays in the chain without being part of it. These pin
// the contract:
//
//   - the auditioning block is in its lane and named by `auditionBlockId`,
//     on an insert slot or in place of a tone block's own tone,
//   - nothing that stores the chain sees it: the DAW state written meanwhile
//     reopens as the chain from before, model bytes included, and no undo
//     step exists yet,
//   - cancel puts the slot (same id) or the block's own tone back, the
//     latter reloading from the bytes held meanwhile (the fake URL would
//     fail any fetch),
//   - commit keeps the tone as one undo step back to the chain from before,
//   - beginning again re-tones the same block,
//   - a whole-chain restore ends the audition.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

namespace {

constexpr int kOwnTone = 1, kOwnModel = 100;

// A tone whose one model is a test file on disk (file: URLs load with no
// network), as the catalog payload loadTone takes.
juce::String auditionTone(int toneId, const char* fileName = "cab-ir-test-2.wav") {
  return "{\"id\":" + juce::String(toneId) +
         ",\"title\":\"Audition\",\"format\":\"ir\",\"models\":[{\"id\":" + juce::String(toneId * 10) +
         ",\"name\":\"cab\",\"model_url\":" +
         juce::JSON::toString(juce::var(juce::URL(testFile(fileName)).toString(false))) + "}]}";
}

// A mono rig holding one loaded IR block.
void seedMonoChain(ChainTestProcessor& proc, const juce::String& blockId) {
  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree(blockId, kOwnTone, kOwnModel), nullptr);
  state.appendChild(left, nullptr);
  proc.restoreFromTree(state);
}

juce::var blockOf(const juce::var& state, const juce::String& blockId) {
  if (const auto* lane = state["chain"].getArray())
    for (const auto& item : *lane)
      if (item["blockId"].toString() == blockId)
        return item;
  return {};
}

juce::StringArray slotIds(const juce::var& state) {
  juce::StringArray ids;
  if (const auto* lane = state["chain"].getArray())
    for (const auto& item : *lane)
      ids.add(item["blockId"].toString());
  return ids;
}

// A tone swapped in place keeps `loaded` (the old engine plays on), so the
// load of interest is over when no block is `modelLoading` anymore.
bool waitForLoadsToLand(TONE3000Processor& proc, int timeoutMs = 20000) {
  const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
  while (juce::Time::getMillisecondCounter() < deadline) {
    bool loading = false;
    // Named so the state outlives the loop over its lane.
    const juce::var state = proc.getChainState(-1);
    if (const auto* lane = state["chain"].getArray())
      for (const auto& item : *lane)
        loading = loading || static_cast<bool>(item["modelLoading"]);
    if (!loading)
      return true;
    juce::Thread::sleep(20);
  }
  return false;
}

// The chain a host would reopen from the state saved right now.
juce::var reopenedChain(TONE3000Processor& proc, ChainTestProcessor& reopened) {
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  reopened.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  return reopened.getChainState(-1);
}

TEST(AuditionTest, PlaysOnAnInsertSlotWithoutJoiningTheChain) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));
  const juce::var before = proc.getChainState(-1);
  const juce::StringArray slotsBefore = slotIds(before);
  const juce::String slot = slotsBefore[1];
  ASSERT_EQ(before["chain"][1]["kind"].toString(), "insert");

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), slot.toStdString()));
  const juce::var during = proc.getChainState(-1);
  const juce::String auditionId = during["auditionBlockId"].toString();
  ASSERT_TRUE(auditionId.isNotEmpty());
  EXPECT_EQ(during["chain"][1]["blockId"].toString(), auditionId);
  EXPECT_EQ(static_cast<int>(during["chain"][1]["tone"]["id"]), 7);
  EXPECT_FALSE(static_cast<bool>(during["canUndo"])) << "an audition is not an edit";
  ASSERT_TRUE(waitForChainLoaded(proc)) << "the auditioned model never loaded";

  // What a host saves meanwhile is the chain from before.
  ChainTestProcessor reopened;
  EXPECT_EQ(laneOf(reopenedChain(proc, reopened), "chain"), laneOf(before, "chain"));

  ASSERT_TRUE(proc.cancelAudition());
  const juce::var after = proc.getChainState(-1);
  EXPECT_TRUE(after["auditionBlockId"].isVoid());
  EXPECT_EQ(slotIds(after), slotsBefore) << "the slot comes back under its own id";
  EXPECT_FALSE(static_cast<bool>(after["canUndo"]));
  EXPECT_FALSE(proc.cancelAudition());
}

TEST(MidiExpressionTest, AuditionDrainsPendingWritesBeforePositionsChange) {
  ChainTestProcessor proc;
  juce::ValueTree state("ChainSnapshot"), left("ChainBlocks"), slot("ChainBlock");
  slot.setProperty("id", "before", nullptr);
  slot.setProperty("type", "insert", nullptr);
  left.appendChild(slot, nullptr);
  left.appendChild(makeIrBlockTree("cab", kOwnTone, kOwnModel), nullptr);
  state.appendChild(left, nullptr);
  proc.restoreFromTree(state);
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.midiMapper.setAdvanced(true);
  auto* first = proc.midiMapper.blockParameter("block1Mix");
  auto* second = proc.midiMapper.blockParameter("block2Mix");
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);

  // The host is stopped, so no callback drains the writes between edits.
  first->setValueNotifyingHost(0.2f);
  ASSERT_TRUE(proc.beginAudition(auditionTone(7), "before"));
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_NEAR(static_cast<float>(blockOf(proc.getChainState(-1), "cab")["params"]["mix"]), 0.2f, 1e-6f);

  first->setValueNotifyingHost(0.8f);  // audition only
  second->setValueNotifyingHost(0.4f);  // cab
  ASSERT_TRUE(proc.cancelAudition());
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  EXPECT_NEAR(static_cast<float>(blockOf(proc.getChainState(-1), "cab")["params"]["mix"]), 0.4f, 1e-6f);
}

TEST(AuditionTest, CommitKeepsTheToneAsOneUndoStep) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));
  const juce::var before = proc.getChainState(-1);

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), slotIds(before)[1].toStdString()));
  const juce::String auditionId = proc.getChainState(-1)["auditionBlockId"].toString();
  ASSERT_TRUE(proc.commitAudition());

  const juce::var kept = proc.getChainState(-1);
  EXPECT_TRUE(kept["auditionBlockId"].isVoid());
  EXPECT_EQ(kept["chain"][1]["blockId"].toString(), auditionId);
  EXPECT_TRUE(static_cast<bool>(kept["canUndo"]));
  EXPECT_FALSE(proc.commitAudition());

  // Now it is the chain: a save holds it, and one undo takes it out again.
  ChainTestProcessor reopened;
  EXPECT_EQ(laneOf(reopenedChain(proc, reopened), "chain"), laneOf(kept, "chain"));
  letAudioGoIdle();
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chain"), laneOf(before, "chain"));
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["canUndo"]));
}

TEST(AuditionTest, PlaysInPlaceOfABlocksToneAndGivesItBack) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), "blk-a"));
  const juce::var during = proc.getChainState(-1);
  EXPECT_EQ(during["auditionBlockId"].toString(), "blk-a");
  EXPECT_EQ(static_cast<int>(blockOf(during, "blk-a")["tone"]["id"]), 7);
  ASSERT_TRUE(waitForLoadsToLand(proc));
  EXPECT_FALSE(static_cast<bool>(blockOf(proc.getChainState(-1), "blk-a")["loadFailed"]));

  // The saved state still holds the block's own tone, bytes and all: it
  // reopens loaded although its URL cannot be fetched.
  ChainTestProcessor reopened;
  const juce::var saved = reopenedChain(proc, reopened);
  EXPECT_EQ(static_cast<int>(blockOf(saved, "blk-a")["tone"]["id"]), kOwnTone);
  ASSERT_TRUE(waitForChainLoaded(reopened));
  EXPECT_FALSE(static_cast<bool>(blockOf(reopened.getChainState(-1), "blk-a")["loadFailed"]));

  letAudioGoIdle();
  ASSERT_TRUE(proc.cancelAudition());
  ASSERT_TRUE(waitForLoadsToLand(proc));
  const juce::var after = blockOf(proc.getChainState(-1), "blk-a");
  EXPECT_EQ(static_cast<int>(after["tone"]["id"]), kOwnTone);
  EXPECT_EQ(static_cast<int>(after["activeModelId"]), kOwnModel);
  EXPECT_TRUE(static_cast<bool>(after["loaded"]));
  EXPECT_FALSE(static_cast<bool>(after["loadFailed"])) << "its model reloads from the held bytes";
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["canUndo"]));
}

TEST(AuditionTest, CommitInPlaceUndoesToTheBlocksOwnTone) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), "blk-a"));
  ASSERT_TRUE(waitForLoadsToLand(proc));
  ASSERT_TRUE(proc.commitAudition());
  EXPECT_EQ(static_cast<int>(blockOf(proc.getChainState(-1), "blk-a")["tone"]["id"]), 7);

  letAudioGoIdle();
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(static_cast<int>(blockOf(proc.getChainState(-1), "blk-a")["tone"]["id"]), kOwnTone);
}

TEST(AuditionTest, TheNextToneTakesOverTheSameBlock) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));
  const juce::var before = proc.getChainState(-1);
  const juce::String slot = slotIds(before)[1];

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), slot.toStdString()));
  const juce::String auditionId = proc.getChainState(-1)["auditionBlockId"].toString();
  ASSERT_TRUE(proc.beginAudition(auditionTone(8, "cab-ir-test.wav"), slot.toStdString()));

  const juce::var during = proc.getChainState(-1);
  EXPECT_EQ(during["auditionBlockId"].toString(), auditionId);
  EXPECT_EQ(static_cast<int>(blockOf(during, auditionId)["tone"]["id"]), 8);
  EXPECT_EQ(laneOf(during, "chain").size(), laneOf(before, "chain").size());

  letAudioGoIdle();
  ASSERT_TRUE(proc.cancelAudition());
  EXPECT_EQ(slotIds(proc.getChainState(-1)), slotIds(before));
}

TEST(AuditionTest, AWholeChainRestoreEndsIt) {
  ChainTestProcessor proc;
  seedMonoChain(proc, "blk-a");
  ASSERT_TRUE(waitForChainLoaded(proc));

  ASSERT_TRUE(proc.beginAudition(auditionTone(7), "blk-a"));
  seedMonoChain(proc, "blk-b");
  const juce::var after = proc.getChainState(-1);
  EXPECT_TRUE(after["auditionBlockId"].isVoid());
  EXPECT_EQ(laneOf(after, "chain").front(), "blk-b");
  EXPECT_FALSE(proc.cancelAudition());
  EXPECT_FALSE(proc.commitAudition());
}

}  // namespace
