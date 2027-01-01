#include "Processor.h"
#include "ChainSnapshotMigration.h"
#include <map>

// #############################
// UNDO / REDO (chain history)
// #############################
//
// Snapshot-based: every chain mutator records the pre-mutation settings
// (ChainHistory entries are settings-only ValueTrees: tone JSON + params,
// never model bytes). Undo/redo restore a snapshot by *reconciling* it
// against the live chains: blocks whose id/tone/model still match keep their
// loaded engines and in-memory model caches, so undoing a knob tweak costs a
// few property writes, while undoing a structural edit only reloads the
// blocks that actually changed.

juce::ValueTree TONE3000Processor::captureChainSnapshot(bool includeModelData) const {
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", stereoEnabled.load(), nullptr);
  // The routing travels with the chains (undo, presets, DAW state all share
  // this shape; ChainSnapshotMigration.h documents it and converts older
  // ones). A routing writes its flag, its home chain and its shared lane,
  // and nothing when unset.
  if (isSpreadPre())
    snapshot.setProperty("spreadPre", true, nullptr);
  if (chainBranch.active) {
    snapshot.setProperty("branched", true, nullptr);
    snapshot.setProperty("branchSide", chainSideName(chainBranch.home), nullptr);
  }
  if (chainMerge.active) {
    snapshot.setProperty("merged", true, nullptr);
    snapshot.setProperty("mergeSide", chainSideName(chainMerge.home), nullptr);
  }
  for (const ChainSide side : kChainSides) {
    if ((side == ChainSide::Head && !chainBranch.active) ||
        (side == ChainSide::Tail && !chainMerge.active))
      continue;
    juce::ValueTree tree(chainSideTreeName(side));
    serializeChainToTree(lane(side), tree, includeModelData);
    snapshot.appendChild(tree, nullptr);
  }

  return snapshot;
}

void TONE3000Processor::pushChainHistory(const juce::String& coalesceKey) {
  // Mid-gesture updates skip the (comparatively pricey) serialization
  // entirely; the entry on top of the stack already holds the pre-gesture
  // state, which is exactly what undo should restore.
  if (chainHistory.shouldCoalesce(coalesceKey))
    return;
  chainHistory.push(captureChainSnapshot(), coalesceKey);
}

void TONE3000Processor::queueActiveModelLoad(ChainBlock& block) {
  // Every bail below leaves the block unloadable, so flag it so the UI shows
  // the retry affordance instead of a loader that can never resolve, and log
  // at release level (these paths are the needle for "stuck loading after
  // relaunch" reports).
  auto bail = [&block](const juce::String& reason) {
    juce::Logger::writeToLog("[ModelLoader] Cannot queue load for block " +
                             juce::String(block.id) + ": " + reason);
    block.loaded = false;
    block.loadFailed = true;
    block.modelLoading = false;
    block.cancelModelLoad();
  };

  juce::DynamicObject* toneObj = block.toneVar.getDynamicObject();
  if (toneObj == nullptr) {
    bail("stored tone JSON did not parse");
    return;
  }

  juce::var modelsVar = toneObj->getProperty("models");
  if (modelsVar.isArray()) {
    for (const auto& modelVar : *modelsVar.getArray()) {
      juce::DynamicObject* modelObj = modelVar.getDynamicObject();
      if (modelObj == nullptr ||
          static_cast<int>(modelObj->getProperty("id")) != block.activeModelId)
        continue;

      const juce::String modelUrl = modelObj->getProperty("model_url").toString();
      const juce::String modelName = modelObj->getProperty("name").toString();

      // loadModelInBackground prefers the block's in-memory model cache and
      // only hits the network when the bytes are gone: ideal for undo/redo.
      queueModelLoad(block, modelUrl, modelName);
      return;
    }
  }

  // The stored tone can't name the active model (no models array, or its
  // entry is gone: states written by older builds could drift toneJson and
  // activeModelId apart). When the state carried the bytes, load straight
  // from the cache instead of stranding the block on a retry that can never
  // resolve (issue #127 logs show exactly this: "not in stored tone JSON"
  // bails on blocks whose bytes sat in the embedded cache). No URL to pass;
  // a cache miss inside the job fails into the same retry UI as the bail.
  if (block.modelCache.count(block.activeModelId) != 0) {
    juce::Logger::writeToLog("[ModelLoader] Active model " + juce::String(block.activeModelId) +
                             " missing from stored tone JSON; loading from cached bytes (block " +
                             juce::String(block.id) + ")");
    queueModelLoad(block, {}, "model " + juce::String(block.activeModelId));
    return;
  }

  if (!modelsVar.isArray()) {
    bail("stored tone JSON has no models array");
    return;
  }
  bail("active model " + juce::String(block.activeModelId) + " not in stored tone JSON");
}

void TONE3000Processor::reconcileChainFromTree(const juce::ValueTree& chainState, Lane& target,
                                               BlockPool& existing, RestoreSource source) {
  const bool liveCue = source == RestoreSource::liveCue;

  for (int i = 0; i < chainState.getNumChildren(); ++i) {
    juce::ValueTree blockState = chainState.getChild(i);
    if (!blockState.hasType("ChainBlock"))
      continue;

    const std::string blockId = blockState.getProperty("id").toString().toStdString();
    const ChainBlockType type =
        chainBlockTypeFromString(blockState.getProperty("type").toString());
    const int toneId = blockState.getProperty("toneId", 0);

    // Reusable when identity matches: same block, same type, same tone. A
    // swapped tone (same id, different tone) rebuilds like a fresh block.
    std::unique_ptr<ChainBlock> block;
    auto it = existing.find(blockId);
    if (it != existing.end() && it->second->holdsTone(type, toneId)) {
      block = std::move(it->second);
      existing.erase(it);
    } else {
      block = std::make_unique<ChainBlock>(blockId, type);
    }

    applyBlockSettings(*block, blockState);

    if (type == ChainBlockType::INSERT) {
      target.push_back(std::move(block));
      continue;
    }

    const int activeModelId = blockState.getProperty("activeModelId", 0);
    const bool modelChanged = block->activeModelId != activeModelId;
    const juce::String toneJson = blockState.getProperty("toneJson").toString();
    if (liveCue) {
      // Reuse the preflight result. Even resolving an existing image URL
      // can hit a slow volume while the output is muted.
      const auto it = stagedEngines->find(blockId);
      jassert(it != stagedEngines->end());
      if (it != stagedEngines->end()) {
        block->toneId = toneId;
        block->toneJson = toneJson;
        block->toneVar = it->second.tone;
        block->toneSummary = it->second.summary;
      }
    } else if (!block->toneVar.isObject() || block->toneJson != toneJson) {
      setToneOnBlock(*block, toneId, toneJson, juce::JSON::parse(toneJson));
    } else {
      block->toneId = toneId;
    }
    block->activeModelId = activeModelId;

    // Live has already restored the stash on its staging worker.
    if (!liveCue)
      restoreBlockArtwork(blockState);

    // A settings undo can reuse both the playing engine and its pending
    // replacement. A preset or project owns its own bytes even for the same ids.
    const bool replacePending = block->modelLoading && source != RestoreSource::history;
    // A gain cut at the input cannot attenuate an old reflection. Use
    // the staged IR if the incoming settings could expose it at a boost.
    const auto gain = [](float level) {
      return juce::Decibels::decibelsToGain((level - 0.5f) * 48.0f);
    };
    const bool replaceTail = liveCue && type == ChainBlockType::IR &&
        (gain(block->inputGainNormalized) < block->inputGainSmoother.getCurrentValue() ||
         gain(block->outputGainNormalized) > block->outputGainSmoother.getCurrentValue() ||
         block->mixNormalized > block->mixSmoother.getCurrentValue() ||
         (block->enabled && block->wetFadeGain.getCurrentValue() < 1.0f));
    if (modelChanged || !block->loaded || replacePending || replaceTail) {
      block->cancelModelLoad();
      block->loaded = false;
      block->loadFailed = false;  // fresh load queued below, back to loading UI
      block->modelLoading = true;
      // Project files and presets embed model bytes; seed the in-memory
      // cache with the ones the block's tone still references (the active
      // model, plus a local tone's full stored list) so those load and
      // switch offline. Anything else is audition dead weight from states
      // written by builds that persisted the whole cache (issue #127):
      // unreachable through the stored tone, so seeding it would only
      // balloon RAM and ride every later save. Skipping it here is what
      // slims an already-bloated project on its next save. Undo snapshots
      // are settings-only (no ModelCache child), so this is a no-op there.
      // (toneJson/activeModelId were applied above, so referencesModel
      // judges against exactly what this restore is installing.)
      const juce::ValueTree cacheState = blockState.getChildWithName("ModelCache");
      for (int j = 0; j < cacheState.getNumChildren(); ++j) {
        const juce::ValueTree cachedModel = cacheState.getChild(j);
        const int modelId = cachedModel.getProperty("modelId");
        if (!block->referencesModel(modelId))
          continue;
        if (block->modelCache.find(modelId) != block->modelCache.end())
          continue;
        const juce::var dataVar = cachedModel.getProperty("data");
        if (const auto* raw = dataVar.getBinaryData()) {
          const auto* bytes = static_cast<const uint8_t*>(raw->getData());
          block->modelCache[modelId].assign(bytes, bytes + raw->getSize());
        } else if (!liveCue) {
          juce::Logger::writeToLog("[Restore] Embedded model bytes for model " +
                                   juce::String(modelId) + " missing (block " +
                                   juce::String(block->id) + "); will refetch");
        }
      }
      // A staged preset switch has this engine ready (see loadPreset) and
      // it goes in right here; everything else loads in the background,
      // and the restore's fade waits for it.
      const bool staged = installStagedEngine(*block, liveCue);
      // File logging may wait on storage. Keep cold-load diagnostics, but
      // never write a line per successfully staged block during a Live mute.
      if (!liveCue || !staged) {
        juce::Logger::writeToLog(
            "[Restore] Block " + juce::String(block->id) + " tone " + juce::String(toneId) +
            " model " + juce::String(activeModelId) +
            (staged ? " installed from staged build"
                    : juce::String(block->modelCache.count(activeModelId) != 0 ? " (cached)"
                                                                               : " (needs fetch)") +
                          " queued for load"));
      }
      if (!staged)
        queueActiveModelLoad(*block);
    }

    if (liveCue) {
      // The switch fade is shorter than a knob glide. Reused engines
      // need the saved trims on the first sample, just like fresh ones.
      block->inputGainSmoother.setCurrentAndTargetValue(gain(block->inputGainNormalized));
      block->outputGainSmoother.setCurrentAndTargetValue(gain(block->outputGainNormalized));
      block->mixSmoother.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, block->mixNormalized));
      block->wetFadeGain.setCurrentAndTargetValue(block->loaded && block->enabled ? 1.0f : 0.0f);
    }
    target.push_back(std::move(block));
  }

  // The caller re-shapes the lanes (alignLaneLengths): snapshots from this
  // build already hold their shape, legacy states/presets that carried a
  // single insert get padded there.
}

TONE3000Processor::Lane TONE3000Processor::restoreChainSnapshot(const juce::ValueTree& stored,
                                                              RestoreSource source) {
  const bool liveCue = source == RestoreSource::liveCue;
  Lane retired;
  if (!stored.isValid())
    return retired;
  const juce::ValueTree snapshot = chain_snapshot::migrated(stored);
  // The restored chain is the whole truth: an audition ends here, its block
  // reconciled like any other the snapshot does not hold.
  audition.reset();

  const auto homeOf = [&](const char* property) {
    return snapshot.getProperty(property).toString() == "right" ? ChainSide::Right
                                                                : ChainSide::Left;
  };
  chainBranch = {static_cast<bool>(snapshot.getProperty("branched", false)), homeOf("branchSide")};
  chainMerge = {static_cast<bool>(snapshot.getProperty("merged", false)), homeOf("mergeSide")};
  // Before any block loads: the placement sets the voice count they build.
  spreadPre.store(static_cast<bool>(snapshot.getProperty("spreadPre", false)));
  const bool wasStereo = stereoEnabled.load();
  const bool snapStereo = static_cast<bool>(snapshot.getProperty("stereoEnabled", false));
  // A Live cue has already built every engine for the destination routing.
  // The model install checks the voice count during reconciliation.
  if (liveCue)
    stereoEnabled.store(snapStereo);

  // Park the live blocks of every lane by id, so the ones the snapshot still
  // holds move back in, whichever lane it has them in, with their engines
  // and model caches intact. A lane whose routing is not set has no tree and
  // comes back empty.
  BlockPool live;
  for (const ChainSide side : kChainSides) {
    auto& l = lane(side);
    const bool wakingRight = !wasStereo && snapStereo && side == ChainSide::Right;
    for (auto& b : l) {
      if (!b)
        continue;
      if (liveCue && b->type != ChainBlockType::INSERT) {
        // Keep compatible histories. Mark a dormant right lane or a changed
        // engine for replacement from the cue, preserving the model cache.
        const auto it = stagedEngines->find(b->id);
        if (it != stagedEngines->end()) {
          const auto& current = b->namEngine;
          const auto& next = it->second.prepared.namEngine;
          const bool changed = current && next &&
              (current->getVoiceCount() != next->getVoiceCount() ||
               current->getOversampleFactor() != next->getOversampleFactor() ||
               current->getSlimmableSize() != next->getSlimmableSize());
          if (wakingRight || !b->loaded || b->modelLoading || changed) {
            // Detach before applyBlockSettings can retier the outgoing NAM.
            // Retain the block and its cache for the prepared replacement.
            it->second.retiredNam = std::move(b->namEngine);
            b->cancelModelLoad();
            b->applyDefaultMixOnLoad = false;
            b->loaded = false;
          }
        }
      }
      live[b->id] = std::move(b);
    }
    l.clear();
  }
  for (const ChainSide side : kChainSides)
    reconcileChainFromTree(snapshot.getChildWithName(chainSideTreeName(side)), lane(side), live, source);
  // Whatever is still parked was removed by this restore; the caller
  // destroys those after releasing chainMutex (engine teardown is heavy).
  for (auto& [id, b] : live)
    retired.push_back(std::move(b));

  if (!liveCue)
    stereoEnabled.store(snapStereo);

  // Every lane gets its shape for the restored routing, so the rig comes
  // back exactly as it looked when the snapshot was taken.
  alignLaneLengths();
  enforceBranchInputMode();

  // Mirrors setStereoMode: the right chain's engines must be ready before the
  // audio thread starts running them. (The other lanes are always live, so
  // their blocks are prepared as they load, like the Left chain's.)
  if (snapStereo && !wasStereo && !liveCue)
    prepareChain(lane(ChainSide::Right));

  // Engines kept by the reconciliation were built for the voice count in
  // force when they loaded. A restore can move the requirement (a stereo
  // snapshot landing while dual mono is selected, a different Spread
  // placement, a DAW state carrying a different input mode than the
  // instance had), so re-check it here; every
  // restore path holds its fade until the queued loads settle.
  requeueNamEnginesForVoiceCount();

  // Restores can add/remove/retire IR blocks wholesale (undo/redo, presets,
  // project load), so resync the host-facing tail length.
  refreshIrTailLength();

  bumpChainRevision();
  return retired;
}

bool TONE3000Processor::undoChain() {
  // No-op undos (hotkey spam at the stack end) must not dip the audio, so
  // check the stack before arming the fade.
  {
    juce::ScopedLock lock(chainMutex);
    if (!chainHistory.canUndo())
      return false;
  }

  supersedeStagedPreset();

  // A restore can restructure the chain arbitrarily; mute-splice it like
  // any structural edit. Constructed before the lock: the audio thread
  // needs chainMutex to run the fade down.
  ChainEditFade editFade(*this);

  Lane retired;  // destroyed after the lock; see restoreChainSnapshot
  {
    juce::ScopedLock lock(chainMutex);
    if (!chainHistory.canUndo())
      return false;
    retired = restoreChainSnapshot(chainHistory.undo(captureChainSnapshot()), RestoreSource::history);
  }
  DBG("Chain undo applied");

  // The restore may have queued background reloads (undone model/tone
  // changes); hold the mute until they land (bounded), not just through
  // the splice, or the dry input plays while the engines rebuild. A
  // settings-only undo has nothing loading and releases immediately.
  editFade.releaseWhenChainLoadsSettle();
  return true;
}

bool TONE3000Processor::redoChain() {
  {
    juce::ScopedLock lock(chainMutex);
    if (!chainHistory.canRedo())
      return false;
  }

  supersedeStagedPreset();

  // See undoChain: mute-splice the restore.
  ChainEditFade editFade(*this);

  Lane retired;  // destroyed after the lock; see restoreChainSnapshot
  {
    juce::ScopedLock lock(chainMutex);
    if (!chainHistory.canRedo())
      return false;
    retired = restoreChainSnapshot(chainHistory.redo(captureChainSnapshot()), RestoreSource::history);
  }
  DBG("Chain redo applied");

  // See undoChain: hold the mute through any queued reloads.
  editFade.releaseWhenChainLoadsSettle();
  return true;
}
