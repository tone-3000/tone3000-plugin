// Chain snapshots written before the head lane existed (presets, DAW
// projects) carry a branch as a tap on one chain. They are converted when
// they are restored (ChainSnapshotMigration.h). These tests pin the
// conversion itself, on bare trees, and the restore path that applies it.
#include <gtest/gtest.h>
#include <limits>

#include "ChainSnapshotMigration.h"
#include "chain_test_helpers.h"

namespace {

using Ids = LaneIds;

juce::ValueTree block(const char* id, const char* type = "ir") {
  juce::ValueTree b("ChainBlock");
  b.setProperty("id", id, nullptr);
  b.setProperty("type", type, nullptr);
  return b;
}

// A snapshot in the legacy shape: those builds always wrote both branch
// properties, an empty tap id meaning unbranched.
juce::ValueTree legacy(bool stereo, const Ids& left, const Ids& right, const char* branchSide,
                       const char* tapId) {
  juce::ValueTree s("ChainSnapshot");
  s.setProperty("stereoEnabled", stereo, nullptr);
  s.setProperty("branchSide", branchSide, nullptr);
  s.setProperty("branchAfterBlockId", tapId, nullptr);
  juce::ValueTree l("ChainBlocks"), r("RightChainBlocks");
  for (const auto& id : left)
    l.appendChild(block(id.c_str(), juce::String(id).startsWith("ins") ? "insert" : "ir"), nullptr);
  for (const auto& id : right)
    r.appendChild(block(id.c_str(), juce::String(id).startsWith("ins") ? "insert" : "ir"), nullptr);
  s.appendChild(l, nullptr);
  s.appendChild(r, nullptr);
  return s;
}

Ids idsOf(const juce::ValueTree& snapshot, const char* lane) {
  Ids out;
  for (const auto& b : snapshot.getChildWithName(lane))
    out.push_back(b.getProperty("id").toString().toStdString());
  return out;
}

}  // namespace

TEST(ChainSnapshotMigration, CurrentSnapshotsPassThroughUntouched) {
  juce::ValueTree current("ChainSnapshot");
  current.setProperty("stereoEnabled", true, nullptr);
  current.setProperty("branched", true, nullptr);
  current.setProperty("branchSide", "right", nullptr);
  current.appendChild(juce::ValueTree("HeadChainBlocks"), nullptr);
  const auto out = chain_snapshot::migrated(current);
  EXPECT_TRUE(out == current);  // the same tree, not a copy
}

TEST(ChainSnapshotMigration, EffectTypesOnlyUpgradeRecognizedInsertSlots) {
  for (const auto* kind : {"delay", "flanger"}) {
    auto slot = block("fx", "insert");
    slot.setProperty("effectType", kind, nullptr);
    EXPECT_EQ(chain_snapshot::blockType(slot), kind);
    EXPECT_EQ(slot.getProperty("type").toString(), "insert");  // old readers see a free slot
    EXPECT_EQ(chain_snapshot::blockType(block("fx", kind)), kind);  // undo
  }

  auto future = block("fx", "insert");
  future.setProperty("effectType", "unknown", nullptr);
  EXPECT_EQ(chain_snapshot::blockType(future), "insert");
  auto model = block("cab", "ir");
  model.setProperty("effectType", "delay", nullptr);
  EXPECT_EQ(chain_snapshot::blockType(model), "ir");
}

TEST(ChainSnapshotMigration, ReusedEffectIgnoresModelDataAndDefaultsMissingOrInvalidSettings) {
  juce::ValueTree snapshot("ChainSnapshot"), left("ChainBlocks");
  auto fx = makeIrBlockTree("fx", 1, 100);
  fx.setProperty("type", "insert", nullptr);
  fx.setProperty("effectType", "delay", nullptr);
  fx.setProperty("fxTime", 123, nullptr);
  fx.setProperty("fxFeedback", 0.6, nullptr);
  fx.setProperty("mix", 1.0, nullptr);
  left.appendChild(fx, nullptr);
  snapshot.appendChild(left, nullptr);

  ChainTestProcessor proc;
  proc.restoreFromTree(snapshot);
  const auto initial = proc.getChainState(-1)["chain"][0];
  ASSERT_EQ(initial["effect"].toString(), "delay");
  EXPECT_TRUE(static_cast<bool>(initial["loaded"]));
  EXPECT_FALSE(static_cast<bool>(initial["modelLoading"]));
  EXPECT_FLOAT_EQ(static_cast<float>(initial["params"]["fxTime"]), 123.0f);

  fx.removeProperty("fxTime", nullptr);
  fx.setProperty("fxFeedback", "invalid", nullptr);
  fx.setProperty("mix", std::numeric_limits<double>::quiet_NaN(), nullptr);
  proc.restoreFromTree(snapshot);
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ASSERT_GT(saved.getSize(), 4u);
  const auto root = juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                                  saved.getSize() - 4);
  const auto slot = root.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(slot.getProperty("type").toString(), "insert");
  EXPECT_EQ(slot.getProperty("effectType").toString(), "delay");
  EXPECT_FALSE(slot.hasProperty("toneJson"));
  EXPECT_FALSE(slot.hasProperty("activeModelId"));
  EXPECT_FALSE(slot.getChildWithName("ModelCache").isValid());
  const auto defaults = defaultEffectParams(ChainEffect::delay);
  EXPECT_FLOAT_EQ(static_cast<float>(slot["fxTime"]), defaults.fxTime);
  EXPECT_FLOAT_EQ(static_cast<float>(slot["fxFeedback"]), defaults.fxFeedback);
  EXPECT_FLOAT_EQ(static_cast<float>(slot["mix"]), defaultEffectMix(ChainEffect::delay));
}

TEST(ChainSnapshotMigration, TrunkBlocksUpToTheTapBecomeTheHead) {
  const auto in = legacy(true, {"a", "b", "c", "ins-1"}, {"x", "ins-2"}, "left", "b");
  const auto out = chain_snapshot::migrated(in);

  EXPECT_TRUE(static_cast<bool>(out.getProperty("branched")));
  EXPECT_EQ(out.getProperty("branchSide").toString(), "left");
  EXPECT_FALSE(out.hasProperty("branchAfterBlockId"));
  EXPECT_EQ(idsOf(out, "HeadChainBlocks"), (Ids{"a", "b"}));
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"c", "ins-1"}));
  EXPECT_EQ(idsOf(out, "RightChainBlocks"), (Ids{"x", "ins-2"}));

  // The stored tree is not modified: migration works on a copy.
  EXPECT_TRUE(in.hasProperty("branchAfterBlockId"));
  EXPECT_EQ(idsOf(in, "ChainBlocks"), (Ids{"a", "b", "c", "ins-1"}));
}

TEST(ChainSnapshotMigration, ARightTrunkGivesItsBlocksToTheHead) {
  const auto out = chain_snapshot::migrated(legacy(true, {"x"}, {"a", "b"}, "right", "a"));
  EXPECT_EQ(out.getProperty("branchSide").toString(), "right");
  EXPECT_EQ(idsOf(out, "HeadChainBlocks"), (Ids{"a"}));
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"x"}));
  EXPECT_EQ(idsOf(out, "RightChainBlocks"), (Ids{"b"}));
}

TEST(ChainSnapshotMigration, EmptySlotsAheadOfTheTapTravelWithIt) {
  const auto out = chain_snapshot::migrated(legacy(true, {"ins-0", "a", "b"}, {}, "left", "a"));
  EXPECT_EQ(idsOf(out, "HeadChainBlocks"), (Ids{"ins-0", "a"}));
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"b"}));
}

TEST(ChainSnapshotMigration, UnbranchedAndStaleTapsRestoreUnbranched) {
  for (const char* tap : {"", "gone", "ins-1"}) {  // no tap, missing block, an empty slot
    const auto out = chain_snapshot::migrated(legacy(true, {"a", "ins-1"}, {"x"}, "left", tap));
    EXPECT_FALSE(out.hasProperty("branched")) << tap;
    EXPECT_FALSE(out.hasProperty("branchSide")) << tap;
    EXPECT_FALSE(out.hasProperty("branchAfterBlockId")) << tap;
    EXPECT_FALSE(out.getChildWithName("HeadChainBlocks").isValid()) << tap;
    EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"a", "ins-1"})) << tap;
  }
  // A tap that names a block of the other chain is stale too.
  const auto out = chain_snapshot::migrated(legacy(true, {"a"}, {"x"}, "left", "x"));
  EXPECT_FALSE(out.hasProperty("branched"));
}

// Mono mode played the Left chain alone. A dormant branch on the Left chain
// keeps playing the same blocks through the head; one on the Right chain
// would add blocks mono mode never played, so it is dropped.
TEST(ChainSnapshotMigration, AMonoSnapshotKeepsPlayingWhatItPlayed) {
  const auto leftTrunk = chain_snapshot::migrated(legacy(false, {"a", "b"}, {"x"}, "left", "a"));
  EXPECT_TRUE(static_cast<bool>(leftTrunk.getProperty("branched")));
  EXPECT_EQ(idsOf(leftTrunk, "HeadChainBlocks"), (Ids{"a"}));
  EXPECT_EQ(idsOf(leftTrunk, "ChainBlocks"), (Ids{"b"}));

  const auto rightTrunk = chain_snapshot::migrated(legacy(false, {"a"}, {"x", "y"}, "right", "x"));
  EXPECT_FALSE(rightTrunk.hasProperty("branched"));
  EXPECT_EQ(idsOf(rightTrunk, "ChainBlocks"), (Ids{"a"}));
  EXPECT_EQ(idsOf(rightTrunk, "RightChainBlocks"), (Ids{"x", "y"}));
}

TEST(ChainSnapshotMigration, MigratingTwiceChangesNothing) {
  const auto once = chain_snapshot::migrated(legacy(true, {"a", "b"}, {"x"}, "left", "a"));
  const auto twice = chain_snapshot::migrated(once);
  EXPECT_TRUE(twice.isEquivalentTo(once));
}

// The restore path: a legacy state loads into the head lane, and what the
// processor then saves is the current shape.
TEST(ChainSnapshotMigration, ALegacyStateRestoresBranchedAndSavesInTheCurrentShape) {
  juce::ValueTree rig("ChainSnapshot");
  rig.setProperty("stereoEnabled", true, nullptr);
  rig.setProperty("branchSide", "left", nullptr);
  rig.setProperty("branchAfterBlockId", "blk-a", nullptr);
  juce::ValueTree left("ChainBlocks"), right("RightChainBlocks");
  left.appendChild(makeIrBlockTree("blk-a", 1, 100), nullptr);
  left.appendChild(makeIrBlockTree("blk-b", 2, 101), nullptr);
  right.appendChild(makeIrBlockTree("blk-x", 3, 102), nullptr);
  rig.appendChild(left, nullptr);
  rig.appendChild(right, nullptr);

  ChainTestProcessor proc;
  proc.restoreFromTree(rig, "stereo");

  const juce::var state = proc.getChainState(-1);
  EXPECT_TRUE(state["branch"].isObject());
  EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
  const auto leftNow = laneOf(state, "chain");
  ASSERT_FALSE(leftNow.empty());
  EXPECT_EQ(leftNow.front(), "blk-b");
  EXPECT_EQ(laneOf(state, "chainRight").front(), "blk-x");
  // A branched rig has one source: the stereo feed the old state carried
  // is resolved to a definite channel, as it was on load before.
  EXPECT_NE(state["inputMode"].toString(), "stereo");

  // Removing the branch returns the shared block to the chain it came from.
  ASSERT_TRUE(proc.clearChainBranch());
  const auto unbranched = laneOf(proc.getChainState(-1), "chain");
  ASSERT_GE(unbranched.size(), 2u);
  EXPECT_EQ(unbranched[0], "blk-a");
  EXPECT_EQ(unbranched[1], "blk-b");

  // And back: the saved state is in the current shape and restores as is.
  ASSERT_TRUE(proc.undoChain());
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor reloaded;
  reloaded.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  EXPECT_EQ(laneOf(reloaded.getChainState(-1), "chainHead"), (Ids{"blk-a"}));
}
