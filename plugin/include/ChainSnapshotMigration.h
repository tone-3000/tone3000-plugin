#pragma once
#include <juce_data_structures/juce_data_structures.h>

/**
 * Chain snapshots (presets, DAW state, undo entries) written by builds
 * older than the current routing model, brought to the current shape.
 *
 * Migration is lazy and in memory: a snapshot is converted when it is
 * restored, and nothing on disk changes until the user saves again. A
 * snapshot already in the current shape is returned as is (no copy).
 *
 * Current shape (see TONE3000Processor::captureChainSnapshot):
 *
 *   ChainSnapshot  stereoEnabled
 *                  branched, branchSide   only when branched
 *                  merged,   mergeSide    only when merged
 *     HeadChainBlocks                     only when branched
 *     ChainBlocks                         the Left chain
 *     RightChainBlocks
 *     TailChainBlocks                     only when merged
 *
 * Legacy branch (marked by a `branchAfterBlockId` property, which those
 * builds always wrote): the branch was a tap on a tone block of one "trunk"
 * chain (`branchSide`), whose blocks up to the tap fed the other chain too.
 * Those blocks are what the Head lane holds, so they move there and the rig
 * plays the same:
 *
 *   L: [A]─┬─[B]      branchSide left          Head: [A]   L: [B]
 *          └─[X]      branchAfterBlockId A                 R: [X]
 *
 *  - No tap, or a tap that is not a tone block of its trunk: unbranched,
 *    as those builds played it.
 *  - Mono snapshot whose dormant branch tapped the Right chain: unbranched.
 *    Mono mode never played the Right chain, and it does play the Head.
 */
namespace chain_snapshot {

// On disk an effect occupies an insert slot. Readers predating effects
// play that slot dry (an unknown block type would be read as a missing IR).
// Undo snapshots and the block clipboard use the live type directly.
inline juce::String blockType(const juce::ValueTree& block) {
  const auto type = block.getProperty("type").toString();
  if (type == "insert") {
    const auto effect = block.getProperty("effectType").toString();
    // Keep the original internal slot type for history and the clipboard.
    if (effect == "plugin" && block.hasProperty("pluginFormat")) return "vst3";
    if (effect == "vst3")
      return effect;
  }
  return type;
}

inline juce::ValueTree migrated(const juce::ValueTree& snapshot) {
  static const juce::Identifier legacyTap("branchAfterBlockId"), branchSide("branchSide");
  if (!snapshot.hasProperty(legacyTap))
    return snapshot;

  juce::ValueTree out = snapshot.createCopy();
  const juce::String tapId = out.getProperty(legacyTap).toString();
  const bool trunkRight = out.getProperty(branchSide).toString() == "right";
  out.removeProperty(legacyTap, nullptr);
  out.removeProperty(branchSide, nullptr);

  const bool stereo = static_cast<bool>(out.getProperty("stereoEnabled", false));
  if (tapId.isEmpty() || (!stereo && trunkRight))
    return out;

  juce::ValueTree trunk = out.getChildWithName(trunkRight ? "RightChainBlocks" : "ChainBlocks");
  int tapIndex = -1;
  for (int i = 0; i < trunk.getNumChildren(); ++i) {
    const auto block = trunk.getChild(i);
    if (block.getProperty("id").toString() == tapId && block.getProperty("type").toString() != "insert")
      tapIndex = i;
  }
  if (tapIndex < 0)
    return out;

  juce::ValueTree head("HeadChainBlocks");
  for (int i = 0; i <= tapIndex; ++i) {
    juce::ValueTree block = trunk.getChild(0);
    trunk.removeChild(0, nullptr);
    head.appendChild(block, nullptr);
  }
  out.addChild(head, 0, nullptr);
  out.setProperty("branched", true, nullptr);
  out.setProperty(branchSide, trunkRight ? "right" : "left", nullptr);
  return out;
}

}  // namespace chain_snapshot
