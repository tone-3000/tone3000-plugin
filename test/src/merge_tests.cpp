// Chain merge tests
//
// The merge of a stereo rig (see setChainMerge in ProcessorChain.cpp and
// plugin/docs/chain-merge-spec.md): the Tail lane is shared after the two
// chains, and both run through it. These pin the feature's contracts:
//
//   - "merge here" works from either chain: the rest of that chain becomes
//     the tail, and removing the merge puts the tail back,
//   - a rig has one merge, and it does not move: a second is rejected,
//   - the merge is tied to no block: blocks and empty slots move across it
//     freely, and the chains keep exactly what is put in them,
//   - a branch and a merge are independent of each other,
//   - swapChains leaves the tail alone, mono mode plays Left into the tail,
//     the merge survives a state round trip, and a tail without a merge is
//     never lost,
//   - a branch merged straight back is the mono chain, and a branched
//     dual-cab rig merged at the chain ends is the mono amp + cab rig, across
//     host rates and oversampling,
//   - the merge joins the chains, not the channels: an IR-only tail keeps
//     each chain on its side, the pans act at the merge, and a NAM in the
//     tail hears ½(L + R),
//   - balance, solo, polarity and Align act on the chains at the merge, and
//     the Align deck sections do nothing while merged,
//   - a chain's NAM hands off at calibrated level when the tail holds a NAM,
//   - multi-core scheduling does not change a merged rig's output, and
//     setting / clearing a merge under signal never clicks,
//   - auto-align measures a merged rig's two chains exactly as it measures
//     them unmerged, without the tail swallowing the probe, and auto
//     balance listens to the chains at the merge point.
#include "PresetFile.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr int kBlock = 512;

using Blocks = std::vector<juce::ValueTree>;
using StereoOut = std::pair<std::vector<float>, std::vector<float>>;

// A ChainSnapshot with the given lanes; routing properties are set on the
// returned tree by the caller (the same properties the real state carries).
juce::ValueTree makeRig(bool stereo, const Blocks& leftBlocks, const Blocks& rightBlocks) {
  juce::ValueTree state("ChainSnapshot");
  state.setProperty("stereoEnabled", stereo, nullptr);
  juce::ValueTree left("ChainBlocks");
  for (const auto& b : leftBlocks)
    left.appendChild(b, nullptr);
  state.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  for (const auto& b : rightBlocks)
    right.appendChild(b, nullptr);
  state.appendChild(right, nullptr);
  return state;
}

// Takes blocks out of chain `side` for the caller to place: the ones up to
// and including `afterId` (`upTo`), or the ones after it.
std::vector<juce::ValueTree> takeBlocks(juce::ValueTree rig, const char* side, const char* afterId,
                                        bool upTo) {
  juce::ValueTree chain =
      rig.getChildWithName(juce::String(side) == "right" ? "RightChainBlocks" : "ChainBlocks");
  int at = -1;
  for (int i = 0; i < chain.getNumChildren(); ++i)
    if (chain.getChild(i).getProperty("id").toString() == afterId)
      at = i;
  EXPECT_GE(at, 0) << afterId << " is not in the " << side << " chain";
  std::vector<juce::ValueTree> taken;
  if (at < 0)
    return taken;
  const int first = upTo ? 0 : at + 1;
  const int count = upTo ? at + 1 : chain.getNumChildren() - first;
  for (int i = 0; i < count; ++i) {
    taken.push_back(chain.getChild(first));
    chain.removeChild(first, nullptr);
  }
  return taken;
}

// Branches the rig the way the "branch here" gesture does: the blocks of
// chain `side` up to and including `afterId` become the head lane. (On a rig
// that is merged too, merge first: both name a block of the chain.)
juce::ValueTree withBranch(juce::ValueTree rig, const char* side, const char* afterId) {
  juce::ValueTree head("HeadChainBlocks");
  for (const auto& block : takeBlocks(rig, side, afterId, true))
    head.appendChild(block, nullptr);
  rig.addChild(head, 0, nullptr);
  rig.setProperty("branched", true, nullptr);
  rig.setProperty("branchSide", side, nullptr);
  return rig;
}

// Merges the rig the way the "merge here" gesture does: the blocks of chain
// `side` after `afterId` become the tail lane.
juce::ValueTree withMerge(juce::ValueTree rig, const char* side, const char* afterId) {
  juce::ValueTree tail("TailChainBlocks");
  for (const auto& block : takeBlocks(rig, side, afterId, false))
    tail.appendChild(block, nullptr);
  rig.appendChild(tail, nullptr);
  rig.setProperty("merged", true, nullptr);
  rig.setProperty("mergeSide", side, nullptr);
  return rig;
}

struct RateConfig {
  double hostRate = kFs;
  bool oversample = false;  // 8x
};

void prepare(ChainTestProcessor& proc, const RateConfig& cfg = {}) {
  proc.setPlayConfigDetails(2, 2, cfg.hostRate, kBlock);
  if (cfg.oversample) {
    proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1.0f);
    proc.parameters.getParameter("osFactor")->setValueNotifyingHost(1.0f);  // index 2 = 8x
  }
  proc.prepareToPlay(cfg.hostRate, kBlock);
}

void load(ChainTestProcessor& proc, const juce::ValueTree& rig) {
  proc.restoreFromTree(rig);
  ASSERT_TRUE(waitForChainLoaded(proc)) << "blocks never finished loading from cache";
}

void setParam(TONE3000Processor& proc, const char* id, float normalized) {
  proc.parameters.getParameter(id)->setValueNotifyingHost(normalized);
}

// Prepare, load and drive a rig with the given per-channel input.
StereoOut runRig(const juce::ValueTree& rig, const std::vector<float>& inL,
                 const std::vector<float>& inR, const RateConfig& cfg = {}) {
  ChainTestProcessor proc;
  prepare(proc, cfg);
  load(proc, rig);
  return processStereoLR(proc, inL, inR);
}

float settledPeak(const std::vector<float>& x, size_t skip = 48000) {
  float peak = 0.0f;
  for (size_t i = skip; i < x.size(); ++i)
    peak = std::max(peak, std::abs(x[i]));
  return peak;
}

double settledRms(const std::vector<float>& x, size_t skip = 48000) {
  double sum = 0.0;
  for (size_t i = skip; i < x.size(); ++i)
    sum += static_cast<double>(x[i]) * x[i];
  return std::sqrt(sum / static_cast<double>(x.size() - skip));
}

int laneSize(const juce::var& state, const char* key) {
  const auto* arr = state[key].getArray();
  return arr == nullptr ? -1 : arr->size();
}

// Drives startAutoOffset to its terminal poll payload on silent input (the
// probe supplies its own stimulus). Empty var = never finished.
juce::var runProbe(TONE3000Processor& proc) {
  proc.startAutoOffset();
  juce::AudioBuffer<float> buffer(2, kBlock);
  juce::MidiBuffer midi;
  for (int block = 0; block < 400; ++block) {
    buffer.clear();
    proc.processBlock(buffer, midi);
    const juce::var poll = proc.pollAutoOffset();
    const juce::String state = poll["state"].toString();
    if (state == "done" || state == "timeout")
      return poll;
  }
  return {};
}

const RateConfig kRateMatrix[] = {{48000.0, false}, {48000.0, true}, {44100.0, false},
                                  {44100.0, true}};

juce::String describe(const RateConfig& cfg) {
  return juce::String(cfg.hostRate, 0) + " Hz, oversampling " + (cfg.oversample ? "8x" : "off");
}

}  // namespace

// ---------------------------------------------------------------- routing rules

using Ids = LaneIds;

TEST(ChainMergeTest, RequiresStereoAndASlotOfAChain) {
  ChainTestProcessor proc;

  // Mono mode: no second chain to merge.
  EXPECT_FALSE(proc.setChainMerge("left", "whatever"));

  proc.setStereoMode(true);
  EXPECT_FALSE(proc.setChainMerge("left", "not-a-block"));
  EXPECT_FALSE(proc.getChainState(-1)["merge"].isObject());
  EXPECT_FALSE(proc.getChainState(-1)["chainTail"].isArray());
  EXPECT_FALSE(proc.clearChainMerge());

  // Any slot of a chain will do, an empty one included, but only on the
  // chain named, and the tail is not a chain.
  const juce::var state = proc.getChainState(-1);
  const std::string insertId = (*state["chain"].getArray())[0]["blockId"].toString().toStdString();
  EXPECT_FALSE(proc.setChainMerge("right", insertId));
  EXPECT_FALSE(proc.setChainMerge("tail", insertId));
  EXPECT_TRUE(proc.setChainMerge("left", insertId));
  EXPECT_TRUE(proc.getChainState(-1)["merge"].isObject());
  EXPECT_TRUE(proc.clearChainMerge());
}

// "Merge here" from either chain: the rest of that chain becomes the front
// of the tail, the other chain is left alone, and both close onto their
// last blocks with no empty slot added.
TEST(ChainMergeTest, MergeHereMovesTheRestOfThatChainIntoTheTail) {
  for (const bool fromRight : {false, true}) {
    SCOPED_TRACE(fromRight ? "from the right chain" : "from the left chain");
    ChainTestProcessor proc;
    if (fromRight)
      seedStereoChains(proc, {"blk-r"}, {"blk-a", "blk-b", "blk-c"});
    else
      seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r"});
    const char* side = fromRight ? "right" : "left";
    const char* chain = fromRight ? "chainRight" : "chain";
    const char* other = fromRight ? "chain" : "chainRight";

    ASSERT_TRUE(proc.setChainMerge(side, "blk-a"));
    {
      const juce::var state = proc.getChainState(-1);
      ASSERT_TRUE(state["merge"].isObject());
      EXPECT_EQ(laneOf(state, chain), (Ids{"blk-a"}));
      EXPECT_EQ(laneOf(state, other), (Ids{"blk-r"}));
      // The rig still shows kMinLaneSlots columns and ends in a free slot.
      EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "blk-c", "+", "+"}));
      // Unlike a branch, a merge keeps both inputs: the feed stays stereo.
      EXPECT_EQ(state["inputMode"].toString(), "stereo");
    }

    // Removing the merge puts the shared blocks back where they came from.
    ASSERT_TRUE(proc.clearChainMerge());
    {
      const juce::var state = proc.getChainState(-1);
      EXPECT_FALSE(state["merge"].isObject());
      EXPECT_FALSE(state["chainTail"].isArray());
      EXPECT_EQ(laneOf(state, chain), (Ids{"blk-a", "blk-b", "blk-c", "+", "+"}));
      EXPECT_EQ(laneSize(state, other), kMinLaneSlots);
    }
    ASSERT_TRUE(proc.undoChain());
    EXPECT_EQ(laneOf(proc.getChainState(-1), "chainTail"), (Ids{"blk-b", "blk-c", "+", "+"}));
  }
}

// A rig has one merge and it does not move: a second "merge here" is
// rejected and changes nothing. To merge somewhere else, remove it first.
TEST(ChainMergeTest, ASecondMergeIsRejectedUntilTheFirstIsRemoved) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r", "blk-s"});

  ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainTail"), (Ids{"+", "+", "+"}));

  EXPECT_FALSE(proc.setChainMerge("right", "blk-r"));
  EXPECT_FALSE(proc.setChainMerge("left", "blk-a"));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-a", "blk-b"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r", "blk-s"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"+", "+", "+"}));
  }

  ASSERT_TRUE(proc.clearChainMerge());
  ASSERT_TRUE(proc.setChainMerge("right", "blk-r"));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-a", "blk-b"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-s", "+", "+"}));
  }

  // The rejected calls left no undo step: set, clear, set.
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainTail"), (Ids{"+", "+", "+"}));
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.getChainState(-1)["merge"].isObject());
}

// The merge is the boundary between the chains and the tail, tied to no
// block: tone blocks and empty slots move across it both ways, and the
// chains keep exactly what is put in them.
TEST(ChainMergeTest, BlocksAndEmptySlotsMoveAcrossTheMerge) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));

  // The block just before the merge, to just after it, and back.
  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "tail", 0));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chain"), (Ids{"blk-a"}));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainTail"), (Ids{"blk-b", "+", "+", "+"}));
  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "left", 1));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chain"), (Ids{"blk-a", "blk-b"}));
  // Into the other chain, before the merge there.
  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "right", 1));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainRight"), (Ids{"blk-r", "blk-b"}));

  // An empty slot dragged out of the tail stays where it is dropped (that
  // is how room is made before the merge); the tail grows a new one.
  const auto firstTailSlot = [&] {
    return (*proc.getChainState(-1)["chainTail"].getArray())[0]["blockId"].toString().toStdString();
  };
  ASSERT_TRUE(proc.moveBlockToChain(firstTailSlot(), "left", 1));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-a", "+"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r", "blk-b"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"+", "+", "+"}));
  }

  // A chain emptied of its blocks keeps one slot: the dry path.
  ASSERT_TRUE(proc.removeChainBlock("blk-b"));
  ASSERT_TRUE(proc.removeChainBlock("blk-r"));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainRight"), (Ids{"+"}));

  // The state round trip keeps the chains as they are.
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor other;
  other.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  const juce::var restored = other.getChainState(-1);
  ASSERT_TRUE(restored["merge"].isObject());
  EXPECT_EQ(laneOf(restored, "chain"), (Ids{"blk-a", "+"}));
  EXPECT_EQ(laneOf(restored, "chainRight"), (Ids{"+"}));

  // Unmerged, each chain keeps its own baseline of empty slots and they
  // stay in their lane.
  ASSERT_TRUE(proc.clearChainMerge());
  const juce::var state = proc.getChainState(-1);
  const std::string slot = (*state["chainRight"].getArray())[0]["blockId"].toString().toStdString();
  EXPECT_FALSE(proc.moveBlockToChain(slot, "left", 0));
  EXPECT_FALSE(proc.moveBlockToChain("blk-a", "tail", 0));
}

// A branch and a merge are independent: either is made and removed with the
// other in place, and blocks move between all four lanes.
TEST(ChainMergeTest, BranchAndMergeAreIndependent) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r", "blk-s"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-b"));
  ASSERT_TRUE(proc.setChainMerge("right", "blk-r"));
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    ASSERT_TRUE(state["merge"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a", "blk-b"}));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-c"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r"}));
    // Four columns ahead of the tail's own block: it ends in one free slot.
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-s", "+"}));
  }

  // Straight from the head to the tail, across both points.
  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "tail", 0));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "blk-s", "+"}));
  }

  // Removing the branch returns the head to the front of its chain and
  // leaves the merge alone; and the other way round.
  ASSERT_TRUE(proc.clearChainBranch());
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_FALSE(state["branch"].isObject());
    EXPECT_FALSE(state["chainHead"].isArray());
    ASSERT_TRUE(state["merge"].isObject());
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-a", "blk-c"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "blk-s", "+"}));
  }
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.clearChainMerge());
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_FALSE(state["merge"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
    // The tail went home to the chain the merge was made on.
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r", "blk-b", "blk-s", "+"}));
  }
}

TEST(ChainMergeTest, StaysThroughSwapChainsAndMonoMode) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainMerge("left", "blk-a"));

  // The tail is shared, so swapping the chains leaves it alone.
  ASSERT_TRUE(proc.swapChains());
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-r"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-a"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "+", "+", "+"}));
  }

  // Mono mode plays the Left chain into the tail: the rig keeps its shape,
  // the bus is one signal, and the routing cannot be changed from here.
  proc.setStereoMode(false);
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["merge"].isObject());
    EXPECT_TRUE(static_cast<bool>(state["merge"]["mono"]));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-r"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "+", "+", "+"}));
    EXPECT_FALSE(proc.clearChainMerge());
  }
  proc.setStereoMode(true);
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["merge"].isObject());
    EXPECT_FALSE(static_cast<bool>(state["merge"]["mono"]));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-a"}));
    EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-b", "+", "+", "+"}));
  }

  // The shared blocks go home with the chain they came from, wherever the
  // swap put it.
  ASSERT_TRUE(proc.clearChainMerge());
  const auto right = laneOf(proc.getChainState(-1), "chainRight");
  ASSERT_GE(right.size(), 2u);
  EXPECT_EQ((Ids(right.begin(), right.begin() + 2)), (Ids{"blk-a", "blk-b"}));
}

TEST(ChainMergeTest, SurvivesStateRoundTrip) {
  juce::MemoryBlock saved;
  {
    ChainTestProcessor proc;
    seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r"});
    ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
    ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));
    proc.getStateInformation(saved);
  }
  ChainTestProcessor proc;
  proc.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  const juce::var state = proc.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
  EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-b"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-r"}));
  EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"blk-c", "+", "+"}));
}

// Mono mode plays Head -> Left -> Tail, so blocks move between those three
// lanes there; the Right chain is out of the rig until stereo comes back.
TEST(ChainMergeTest, BlocksMoveBetweenTheLiveLanesInMonoMode) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));
  proc.setStereoMode(false);

  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "head", 1));
  ASSERT_TRUE(proc.moveBlockToChain("blk-c", "left", 0));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a", "blk-b"}));
    // The slot the emptied chain kept stays where it is, behind the block.
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-c", "+"}));
  }
  EXPECT_FALSE(proc.moveBlockToChain("blk-c", "right", 0));
  EXPECT_FALSE(proc.moveBlockToChain("blk-r", "left", 0));

  proc.setStereoMode(true);
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainRight"), (Ids{"blk-r"}));
}

// A MIDI stomp addresses a tone block by its position on one side's signal
// path: the head, that chain, the tail.
TEST(ChainMergeTest, StompPositionsCountTheSharedLanes) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));

  const auto enabled = [&](const char* laneKey) {
    return static_cast<bool>((*proc.getChainState(-1)[laneKey].getArray())[0]["params"]["enabled"]);
  };
  // The mapper's stomp callback, as a mapped MIDI message delivers it.
  const auto stomp = [&](int position, bool rightLane) {
    proc.midiMapper.onBlockPowerToggle(position, rightLane);
  };
  stomp(0, true);  // the head, from either side
  EXPECT_FALSE(enabled("chainHead"));
  stomp(0, false);
  EXPECT_TRUE(enabled("chainHead"));
  stomp(1, true);  // blk-r
  EXPECT_FALSE(enabled("chainRight"));
  EXPECT_TRUE(enabled("chain"));
  stomp(2, false);  // blk-c, in the tail
  EXPECT_FALSE(enabled("chainTail"));
  stomp(3, false);  // past the end of the path: nothing to toggle
  EXPECT_TRUE(enabled("chain"));
}

// A snapshot that carries tail blocks but no merge (hand-edited or damaged)
// never loses them: they come back at the end of a chain, unmerged.
TEST(ChainMergeTest, ATailWithoutAMergeReturnsToAChain) {
  auto rig = withMerge(makeRig(true, {makeIrBlockTree("blk-a", 1, 100), makeIrBlockTree("blk-b", 2, 101)},
                               {makeIrBlockTree("blk-r", 3, 102)}),
                       "left", "blk-a");
  rig.removeProperty("merged", nullptr);
  ChainTestProcessor proc;
  proc.restoreFromTree(rig);
  const juce::var state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  const auto left = laneOf(state, "chain");
  ASSERT_GE(left.size(), 2u);
  EXPECT_EQ((Ids(left.begin(), left.begin() + 2)), (Ids{"blk-a", "blk-b"}));
}

// ---------------------------------------------------------------- audio

// The anchor identity: branch after a block and merge on the same gap, with
// nothing in between: a head block, two empty chains, an empty tail. Both
// chains carry the same signal, one on each side of the bus at the default
// pans, which is the mono chain with that block, across host rates and
// oversampling.
TEST(ChainMergeTest, BranchMergedStraightBackIsTheMonoChain) {
  const auto in = makeNoise(240 * kBlock, 1001, 0.25f);
  for (const auto& cfg : kRateMatrix) {
    SCOPED_TRACE(describe(cfg));
    const auto mono = runRig(makeRig(false, {makeIrBlockTree("blk-a", 1, 100)}, {}), in, in, cfg);
    const auto merged = runRig(
        withBranch(withMerge(makeRig(true, {makeIrBlockTree("blk-a", 1, 100)}, {}), "left",
                             "blk-a"),
                   "left", "blk-a"),
        in, in, cfg);
    ASSERT_GT(settledPeak(mono.first), 1e-3f);
    EXPECT_EQ(settledMaxChannelDiff(mono.first, merged.first), 0.0f);
    EXPECT_EQ(settledMaxChannelDiff(mono.second, merged.second), 0.0f);
  }
}

// One amp into two copies of the same cab, merged at the lane ends, is the
// mono amp + cab rig.
TEST(ChainMergeTest, BranchedDualCabMergedMatchesMonoAmpCab) {
  const auto in = makeNoise(240 * kBlock, 1002, 0.1f);
  for (const auto& cfg : kRateMatrix) {
    SCOPED_TRACE(describe(cfg));
    const auto mono = runRig(
        makeRig(false, {makeNamBlockTree("blk-amp", 1, 100), makeIrBlockTree("blk-cab", 2, 200)},
                {}),
        in, in, cfg);
    const auto merged = runRig(
        withBranch(withMerge(makeRig(true,
                                     {makeNamBlockTree("blk-amp", 1, 100),
                                      makeIrBlockTree("blk-cab-l", 2, 200)},
                                     {makeIrBlockTree("blk-cab-r", 3, 300)}),
                             "left", "blk-cab-l"),
                   "left", "blk-amp"),
        in, in, cfg);
    ASSERT_GT(settledPeak(mono.first), 1e-3f);
    EXPECT_LT(settledMaxChannelDiff(mono.first, merged.first), 1e-4f);
    EXPECT_LT(settledMaxChannelDiff(mono.second, merged.second), 1e-4f);
  }
}

// A merge joins the chains, not the channels. Two different inputs through
// two lanes into a shared IR: at the default pans each chain stays on its
// side of the bus and the shared block processes each side on its own, so
// the merged rig equals the same two chains run unmerged with the tail block
// duplicated onto both lanes. Merged from the right chain too.
TEST(ChainMergeTest, SharedTailProcessesEachChainOnItsSide) {
  const auto inL = makeNoise(240 * kBlock, 1003, 0.25f);
  const auto inR = makeNoise(240 * kBlock, 1004, 0.25f);
  const auto head = [](const char* id) { return makeIrBlockTree(id, 1, 100); };
  const auto tail = [](const char* id) { return makeIrBlockTree(id, 2, 200, "cab-ir-test-2.wav"); };

  const auto reference =
      runRig(makeRig(true, {head("h"), tail("t-l")}, {tail("t-r")}), inL, inR);
  ASSERT_GT(settledPeak(reference.first), 1e-3f);
  ASSERT_GT(settledPeak(reference.second), 1e-3f);

  const auto merged =
      runRig(withMerge(makeRig(true, {head("h"), tail("t")}, {}), "left", "h"), inL, inR);
  EXPECT_LT(settledMaxChannelDiff(merged.first, reference.first), 1e-5f);
  EXPECT_LT(settledMaxChannelDiff(merged.second, reference.second), 1e-5f);

  // Mirror image: the blocks start on the right lane, fed the right input. The
  // chains keep their sides, so the outputs mirror too.
  const auto mirrored =
      runRig(withMerge(makeRig(true, {}, {head("h"), tail("t")}), "right", "h"), inR, inL);
  EXPECT_LT(settledMaxChannelDiff(mirrored.second, reference.first), 1e-5f);
  EXPECT_LT(settledMaxChannelDiff(mirrored.first, reference.second), 1e-5f);
}

// The pans act at the merge: both chains panned to center put the same mix
// on both sides of the bus, and the state reports a stereo bus.
TEST(ChainMergeTest, PansPlaceTheChainsOnTheBus) {
  const auto inL = makeNoise(240 * kBlock, 1013, 0.25f);
  const auto inR = makeNoise(240 * kBlock, 1014, 0.25f);
  const auto rig = withMerge(makeRig(true,
                                     {makeIrBlockTree("h", 1, 100),
                                      makeIrBlockTree("t", 2, 200, "cab-ir-test-2.wav")},
                                     {}),
                             "left", "h");
  ChainTestProcessor proc;
  prepare(proc);
  load(proc, rig);
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["merge"]["mono"]));
  const auto wide = processStereoLR(proc, inL, inR);
  EXPECT_GT(settledMaxChannelDiff(wide.first, wide.second), 1e-3f);

  ChainTestProcessor centered;
  prepare(centered);
  setParam(centered, "chainPanLeft", 0.5f);
  setParam(centered, "chainPanRight", 0.5f);
  load(centered, rig);
  const auto out = processStereoLR(centered, inL, inR);
  ASSERT_GT(settledPeak(out.first), 1e-3f);
  EXPECT_LT(settledMaxChannelDiff(out.first, out.second), 1e-6f);
  // Constant power: each chain lands at cos(45°) on each side.
  float maxErr = 0.0f;
  for (size_t i = 48000; i < inL.size(); ++i)
    maxErr = std::max(maxErr,
                      std::abs(out.first[i] - std::sqrt(0.5f) * (wide.first[i] + wide.second[i])));
  EXPECT_LT(maxErr, 1e-4f);
}

// An amp is mono by nature: with one after the merge the two chains are
// summed for it, ½(L + R), so it hears both rather than the left one. Two
// lanes holding the same cab make the sum the cab's response to ½(inL + inR),
// so the reference is the mono cab + amp chain fed that.
TEST(ChainMergeTest, NamInTheTailHearsHalfTheSumOfBothLanes) {
  const auto inL = makeNoise(240 * kBlock, 1015, 0.1f);
  const auto inR = makeNoise(240 * kBlock, 1016, 0.1f);

  ChainTestProcessor proc;
  prepare(proc);
  load(proc, withMerge(makeRig(true,
                               {makeIrBlockTree("cab-l", 1, 100), makeNamBlockTree("amp", 2, 200)},
                               {makeIrBlockTree("cab-r", 3, 300)}),
                       "left", "cab-l"));
  EXPECT_TRUE(static_cast<bool>(proc.getChainState(-1)["merge"]["mono"]));
  const auto merged = processStereoLR(proc, inL, inR);
  ASSERT_GT(settledPeak(merged.first), 1e-3f);
  EXPECT_EQ(settledMaxChannelDiff(merged.first, merged.second), 0.0f)
      << "a mono bus must reach both outputs";

  std::vector<float> sum(inL.size());
  for (size_t i = 0; i < sum.size(); ++i)
    sum[i] = 0.5f * (inL[i] + inR[i]);
  const auto mono = runRig(
      makeRig(false, {makeIrBlockTree("cab", 1, 100), makeNamBlockTree("amp", 2, 200)}, {}), sum,
      sum);
  EXPECT_LT(settledMaxChannelDiff(merged.first, mono.first), 1e-4f);
}

TEST(ChainMergeTest, StereoIrInTheTailImagesLikeMonoMode) {
  // The reverb's kernel is over a second long; run long and skip a full tail.
  const auto in = makeNoise(480 * kBlock, 1005, 0.1f);
  const size_t skip = 168000;
  const auto rig = [](bool merged) {
    auto r = makeRig(true,
                     {makeIrBlockTree("blk-cab", 1, 100),
                      makeIrBlockTree("blk-verb", 2, 200, "reverb-ir-stereo-test.wav")},
                     {});
    return merged ? withMerge(r, "left", "blk-cab") : r;
  };

  ChainTestProcessor proc;
  prepare(proc);
  load(proc, rig(true));
  const auto merged = processStereo(proc, in);
  EXPECT_GT(settledMaxChannelDiff(merged.first, merged.second, skip), 1e-3f)
      << "a stereo IR after the merge should decorrelate the outputs";

  // The UI-facing state agrees with the audio: the tail block reports
  // stereo, a block ahead of the merge is still a one-channel lane block.
  const juce::var state = proc.getChainState(-1);
  EXPECT_TRUE(static_cast<bool>(state["stereoIrActive"]));
  for (const auto& item : *state["chain"].getArray())
    if (item["blockId"].toString() == "blk-verb")
      EXPECT_EQ(item["irImage"].toString(), "stereo");

  // Unmerged, the same block sits in a mono lane and can't image.
  ChainTestProcessor unmerged;
  prepare(unmerged);
  load(unmerged, rig(false));
  EXPECT_FALSE(static_cast<bool>(unmerged.getChainState(-1)["stereoIrActive"]));
}

TEST(ChainMergeTest, BalanceSoloAndPolarityActAtTheMerge) {
  // Identical lanes fed one signal, nothing after the merge: at the default
  // settings each side of the bus carries one lane's output, the reference.
  // The lanes are two convolver instances, equal to within float rounding.
  const auto in = makeNoise(240 * kBlock, 1006, 0.25f);
  const auto rig = withMerge(
      makeRig(true, {makeIrBlockTree("blk-l", 1, 100)}, {makeIrBlockTree("blk-r", 2, 200)}),
      "left", "blk-l");

  const auto run = [&](const char* param, float value) {
    ChainTestProcessor proc;
    prepare(proc);
    if (param != nullptr)
      setParam(proc, param, value);
    load(proc, rig);
    return processStereo(proc, in);
  };

  const auto plain = run(nullptr, 0.0f);
  const double reference = settledRms(plain.first);
  ASSERT_GT(reference, 1e-4);
  EXPECT_LT(settledMaxChannelDiff(plain.first, plain.second), 1e-6f);

  // One lane flipped: its side of the bus is the other's negative.
  const auto flipped = run("chainInvertRight", 1.0f);
  float maxSum = 0.0f;
  for (size_t i = 48000; i < in.size(); ++i)
    maxSum = std::max(maxSum, std::abs(flipped.first[i] + flipped.second[i]));
  EXPECT_LT(maxSum, 1e-6f);
  // One lane soloed: the other is muted at the merge.
  const auto solo = run("chainSoloLeft", 1.0f);
  EXPECT_NEAR(settledRms(solo.first) / reference, 1.0, 1e-3);
  EXPECT_LT(settledPeak(solo.second), 1e-6f);
  // Balance hard right: -12 dB on Left, +12 dB on Right.
  const auto tilted = run("outputBalance", 1.0f);
  EXPECT_NEAR(settledRms(tilted.first) / reference, std::pow(10.0, -12.0 / 20.0), 1e-2);
  EXPECT_NEAR(settledRms(tilted.second) / reference, std::pow(10.0, 12.0 / 20.0), 1e-2);
}

TEST(ChainMergeTest, AlignDelaysOneLaneBeforeTheMixAndIgnoresTheDeck) {
  // Signal on the right input only, right lane empty: the right output is
  // that input, so its timing reads straight off the output.
  const auto in = makeNoise(240 * kBlock, 1007, 0.25f);
  const std::vector<float> silence(in.size(), 0.0f);
  const auto rig =
      withMerge(makeRig(true, {makeIrBlockTree("blk-l", 1, 100)}, {}), "left", "blk-l");

  const auto run = [&](bool align, bool deck) {
    ChainTestProcessor proc;
    prepare(proc);
    setParam(proc, "alignEnabled", align ? 1.0f : 0.0f);
    setParam(proc, "alignOffset", 1.0f);  // full right: Right delayed 24 ms
    if (deck) {
      setParam(proc, "alignWobble", 1.0f);
      setParam(proc, "alignWobbleEnabled", 1.0f);
      setParam(proc, "alignCrossoverEnabled", 1.0f);
      setParam(proc, "alignDiffuseEnabled", 1.0f);
    }
    load(proc, rig);
    return processStereoLR(proc, silence, in).second;
  };

  const auto dry = run(false, false);
  const auto delayed = run(true, false);
  ASSERT_GT(settledPeak(dry), 1e-3f);
  EXPECT_EQ(bestCorrelationLag(dry, in, 64000, 8192, 4096), 0);
  EXPECT_EQ(bestCorrelationLag(delayed, in, 64000, 8192, 4096), 1152);  // 24 ms at 48 kHz

  // Wobble, crossover and diffuse stay off at a merge, whatever they say.
  EXPECT_EQ(run(true, true), delayed);
}

// Two parallel amps into a tail amp. Each chain's amp is upstream of the
// tail amp, so both hand off at calibrated level rather than
// loudness-normalize, and identical amps leave their chains at one level.
TEST(ChainMergeTest, BothChainsNamsHandOffWhenTheTailHoldsANam) {
  const auto calibrated = [](const char* id, int tone) {
    return makeNamBlockTree(id, tone, tone * 100, "a2-amp-cab-test.nam");  // carries dBu levels
  };
  ChainTestProcessor proc;
  prepare(proc);
  setParam(proc, "calibrateInput", 1.0f);
  load(proc, withMerge(makeRig(true,
                               {calibrated("blk-mid", 1), makeNamBlockTree("blk-tail", 3, 300)},
                               {calibrated("blk-side", 2)}),
                       "left", "blk-mid"));

  processStereo(proc, makeNoise(240 * kBlock, 1008, 0.1f));
  const juce::var meters = proc.getMeterLevels();
  const auto out = [&](const char* id) { return static_cast<float>(meters["blocks"][id]["out"]); };
  ASSERT_GT(out("blk-mid"), -50.0f);
  EXPECT_NEAR(out("blk-side"), out("blk-mid"), 0.05f)
      << "identical parallel amps left their lanes at different levels";
}

TEST(ChainMergeTest, MultiCoreSchedulingIsBitExact) {
  const auto in = makeNoise(240 * kBlock, 1009, 0.1f);
  const auto rig = withBranch(
      withMerge(makeRig(true,
                        {makeNamBlockTree("blk-pre", 1, 100), makeNamBlockTree("blk-mid", 2, 200),
                         makeIrBlockTree("blk-tail", 3, 300)},
                        {makeNamBlockTree("blk-side", 4, 400, "a2-am-test-2.nam")}),
                "left", "blk-mid"),
      "left", "blk-pre");

  StereoOut outs[2];
  for (const bool multiCore : {false, true}) {
    ChainTestProcessor proc;
    proc.setMultiCoreEnabled(multiCore, /*persist=*/false);
    prepare(proc, {48000.0, true});
    load(proc, rig);
    outs[multiCore ? 1 : 0] = processStereo(proc, in);
  }
  ASSERT_GT(settledPeak(outs[0].first), 1e-3f);
  EXPECT_EQ(outs[0].first, outs[1].first);
  EXPECT_EQ(outs[0].second, outs[1].second);
}

// Setting a merge, moving a block across it and clearing it each reroute
// the chains, so each rides the chain-edit fade: the output may dip to
// silence but must never jump. Measured as the largest sample-to-sample step against the steady
// signal's own.
TEST(ChainMergeTest, SetAndClearUnderSignalNeverClick) {
  ChainTestProcessor proc;
  prepare(proc);
  load(proc, makeRig(true, {makeIrBlockTree("blk-a", 1, 100), makeIrBlockTree("blk-b", 2, 101)},
                     {makeIrBlockTree("blk-r", 3, 102, "cab-ir-test-2.wav")}));

  std::atomic<bool> stop{false};
  std::atomic<float> maxStep{0.0f};
  std::thread pump([&] {
    const int loopFrames = 93 * kBlock;  // 248 whole 250 Hz cycles: seamless loop
    const auto sine = makeSine(loopFrames, 250.0, 0.4f);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    int offset = 0;
    float last[2] = {0.0f, 0.0f};
    while (!stop.load()) {
      buffer.copyFrom(0, 0, sine.data() + offset, kBlock);
      buffer.copyFrom(1, 0, sine.data() + offset, kBlock);
      offset = (offset + kBlock) % loopFrames;
      proc.processBlock(buffer, midi);
      float step = maxStep.load();
      for (int ch = 0; ch < 2; ++ch) {
        const float* x = buffer.getReadPointer(ch);
        for (int i = 0; i < kBlock; ++i) {
          step = std::max(step, std::abs(x[i] - last[ch]));
          last[ch] = x[i];
        }
      }
      maxStep.store(step);
      juce::Thread::sleep(1);  // ~10x real-time
    }
  });

  juce::Thread::sleep(400);  // settle past the restore fade-in
  maxStep.store(0.0f);
  juce::Thread::sleep(200);
  const float steadyStep = maxStep.load();
  ASSERT_GT(steadyStep, 1e-5f) << "the rig should be audibly processing";

  EXPECT_TRUE(proc.setChainMerge("left", "blk-a"));
  juce::Thread::sleep(200);
  EXPECT_TRUE(proc.moveBlockToChain("blk-b", "left", 1));  // back across the merge
  juce::Thread::sleep(200);
  EXPECT_TRUE(proc.clearChainMerge());
  juce::Thread::sleep(200);
  stop.store(true);
  pump.join();

  EXPECT_LE(maxStep.load(), steadyStep * 1.5f + 1e-4f) << "a merge edit stepped the waveform";
}

// ---------------------------------------------------------------- auto tools

// Two genuinely different lanes (the rig auto_offset_tests uses). Merged or
// not, the probe sees the same two lane signals, so it must report the same
// lag. A long reverb in the tail must not change that, and must not play
// the sweep back once the probe unmutes.
TEST(ChainMergeTest, AutoAlignMeasuresTheLanesAndKeepsTheProbeOutOfTheTail) {
  const auto lanes = [](bool withTail) {
    Blocks left = {makeNamBlockTree("amp-l", 1, 100, "a2-amp-cab-test.nam")};
    if (withTail)
      left.push_back(makeIrBlockTree("verb", 4, 103, "reverb-ir-mono-test.wav"));
    return makeRig(true, left,
                   {makeNamBlockTree("amp-r", 2, 101, "a2-am-test-2.nam"),
                    makeIrBlockTree("cab-r", 3, 102, "cab-ir-test-2.wav")});
  };

  ChainTestProcessor unmerged;
  prepare(unmerged);
  load(unmerged, lanes(false));
  const juce::var reference = runProbe(unmerged);
  ASSERT_EQ(reference["state"].toString(), "done")
      << juce::JSON::toString(reference).toStdString();

  for (const auto& cfg : {RateConfig{48000.0, false}, RateConfig{44100.0, true}}) {
    SCOPED_TRACE(describe(cfg));
    ChainTestProcessor ref;
    prepare(ref, cfg);
    load(ref, lanes(false));
    const juce::var expected = runProbe(ref);
    ASSERT_EQ(expected["state"].toString(), "done");

    ChainTestProcessor proc;
    prepare(proc, cfg);
    load(proc, withMerge(lanes(true), "left", "amp-l"));
    const juce::var measured = runProbe(proc);
    ASSERT_EQ(measured["state"].toString(), "done")
        << juce::JSON::toString(measured).toStdString();
    EXPECT_NEAR(static_cast<double>(measured["matchedMs"]),
                static_cast<double>(expected["matchedMs"]), 0.1 * 1000.0 / cfg.hostRate);

    // Silence in after the probe: the sweep must not come back out of the
    // reverb (its kernel is over a second long, so a swallowed sweep rings
    // for the whole window; measured at ~0.3 peak when the tail is fed the
    // probe). What does remain is the lanes' own last decay reaching the
    // tail once the merge resumes, ~1e-4, as it would reach the output of
    // an unmerged rig.
    const std::vector<float> silence(96 * kBlock, 0.0f);
    const auto after = processStereo(proc, silence);
    EXPECT_LT(settledPeak(after.first, 0), 1e-3f) << "the tail played the probe back";
    EXPECT_LT(settledPeak(after.second, 0), 1e-3f);
  }
}

// Identical lanes, right input 6 dB down: auto balance must hear that at the
// merge point (after it the lanes are one signal and there is nothing left
// to measure), at the base chain rate and an oversampled one.
TEST(ChainMergeTest, AutoBalanceListensAtTheMergePoint) {
  const auto inL = makeNoise(250 * kBlock, 1010, 0.25f);  // 2.67 s > the 2 s measurement
  auto inR = inL;
  for (auto& x : inR)
    x *= 0.5f;

  for (const auto& cfg : {RateConfig{48000.0, false}, RateConfig{48000.0, true}}) {
    SCOPED_TRACE(describe(cfg));
    ChainTestProcessor proc;
    prepare(proc, cfg);
    load(proc, withMerge(makeRig(true, {makeIrBlockTree("blk-l", 1, 100)},
                                 {makeIrBlockTree("blk-r", 2, 200)}),
                         "left", "blk-l"));
    // Past the freshly loaded blocks' fade-in, where the lanes' levels are
    // not yet their steady ones.
    processStereoLR(proc, inL, inR);
    proc.startAutoBalance();

    // Halfway through, the poll reports about half the measurement done,
    // whatever rate the tap runs at.
    const size_t half = inL.size() / 2 / kBlock * kBlock;
    processStereoLR(proc, {inL.begin(), inL.begin() + static_cast<std::ptrdiff_t>(half)},
                    {inR.begin(), inR.begin() + static_cast<std::ptrdiff_t>(half)});
    const juce::var midway = proc.pollAutoBalance();
    ASSERT_EQ(midway["state"].toString(), "listening");
    EXPECT_NEAR(static_cast<double>(midway["progress"]), static_cast<double>(half) / (2.0 * kFs),
                0.05);

    processStereoLR(proc, {inL.begin() + static_cast<std::ptrdiff_t>(half), inL.end()},
                    {inR.begin() + static_cast<std::ptrdiff_t>(half), inR.end()});
    const juce::var result = proc.pollAutoBalance();
    ASSERT_EQ(result["state"].toString(), "done");
    EXPECT_NEAR(static_cast<float>(result["matchedDb"]), 6.02f, 0.1f);
  }
}

// The shipped merged preset, read from its real file: a pedal feeding two
// amps (the branch), merged into a shared cab and reverb. (factory_preset_tests.cpp
// pins the file-level invariants and the offline load for every shipped
// preset.)
TEST(ChainMergeTest, ShippedMergedPresetRestoresBranchedAndMerged) {
  const juce::File file = juce::File(T3K_TEST_FILES_DIR)
                              .getParentDirectory()
                              .getParentDirectory()
                              .getChildFile("resources/factory-presets/Dual Orange Merge.t3kpreset");
  if (!file.existsAsFile())
    GTEST_SKIP() << "no resources/factory-presets directory in this checkout";
  const juce::ValueTree snapshot = t3k::presetfile::read(file).getChildWithName("ChainSnapshot");
  ASSERT_TRUE(snapshot.isValid());

  ChainTestProcessor proc;
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));

  const juce::var state = proc.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  ASSERT_TRUE(state["merge"].isObject());

  const auto* head = state["chainHead"].getArray();
  const auto* left = state["chain"].getArray();
  const auto* right = state["chainRight"].getArray();
  const auto* tail = state["chainTail"].getArray();
  ASSERT_NE(head, nullptr);
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  ASSERT_NE(tail, nullptr);
  // The pedal shared ahead of the chains, one amp on each, the cab and
  // reverb IRs shared after the merge. No empty slot before the merge.
  ASSERT_EQ(head->size(), 1);
  EXPECT_EQ((*head)[0]["tone"]["format"].toString(), "nam");
  ASSERT_EQ(left->size(), 1);
  EXPECT_EQ((*left)[0]["kind"].toString(), "tone");
  ASSERT_EQ(right->size(), 1);
  EXPECT_EQ((*right)[0]["kind"].toString(), "tone");
  ASSERT_GE(tail->size(), 2);
  EXPECT_EQ((*tail)[0]["tone"]["format"].toString(), "ir");
  EXPECT_EQ((*tail)[1]["tone"]["format"].toString(), "ir");
}
