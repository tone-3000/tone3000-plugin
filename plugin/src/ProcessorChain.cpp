#include "Processor.h"
#include <algorithm>
#include <cmath>

// ####################
// CHAIN MANAGEMENT
// ####################

bool TONE3000Processor::laneLive(ChainSide side) const {
  switch (side) {
    case ChainSide::Right: return stereoEnabled.load();
    case ChainSide::Head: return chainBranch.active;
    case ChainSide::Tail: return chainMerge.active;
    case ChainSide::Left: break;
  }
  return true;
}

ChainSide TONE3000Processor::activeEditSide() const {
  return laneLive(pendingAddSide) ? pendingAddSide : ChainSide::Left;
}

// The lane loadTone inserts into: the one the UI armed before launching the
// Select flow.
std::vector<std::unique_ptr<ChainBlock>>& TONE3000Processor::activeChain() {
  return lane(activeEditSide());
}

TONE3000Processor::Lane* TONE3000Processor::editableLane(const juce::String& side) {
  const ChainSide named = chainSideFromName(side).value_or(ChainSide::Left);
  return laneLive(named) ? &lane(named) : nullptr;
}

// Find a block by id across all lanes (ids are globally unique).
ChainBlock* TONE3000Processor::findBlockById(const std::string& blockId) {
  for (auto& l : lanes)
    for (auto& b : l)
      if (b && b->id == blockId)
        return b.get();
  return nullptr;
}

namespace {

bool isInsertBlock(const std::unique_ptr<ChainBlock>& b) {
  return b != nullptr && b->type == ChainBlockType::INSERT;
}

std::unique_ptr<ChainBlock> makeInsertBlock() {
  return std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(), ChainBlockType::INSERT);
}

// Index of the slot `blockId` in `l` (a tone block or an insert), or -1.
int slotIndexIn(const std::vector<std::unique_ptr<ChainBlock>>& l, const std::string& blockId) {
  for (int i = 0; i < static_cast<int>(l.size()); ++i)
    if (l[static_cast<size_t>(i)] != nullptr && l[static_cast<size_t>(i)]->id == blockId)
      return i;
  return -1;
}

}  // namespace

// See the declaration for the invariant. Pure bookkeeping: no revision bump,
// no history entry of its own.
void TONE3000Processor::normalizeLaneInserts(Lane& l, int slotsBefore) {
  int inserts = static_cast<int>(std::count_if(l.begin(), l.end(), isInsertBlock));
  const int tones = static_cast<int>(l.size()) - inserts;
  const int required = std::max(kMinLaneSlots - slotsBefore - tones, 1);

  // Trim overshoot back-to-front so slots the user positioned stay put.
  for (int i = static_cast<int>(l.size()) - 1; i >= 0 && inserts > required; --i) {
    if (isInsertBlock(l[static_cast<size_t>(i)])) {
      l.erase(l.begin() + i);
      --inserts;
    }
  }

  while (inserts < required) {
    l.push_back(makeInsertBlock());
    ++inserts;
  }
}

// Everything loadTone/swapTone need from a raw tone JSON string.
struct TONE3000Processor::ParsedTone {
  bool valid = false;
  int toneId = 0;
  int firstModelId = 0;
  juce::String modelUrl;
  juce::String modelName;
  ChainBlockType type = ChainBlockType::NAM;
  // Parsed tone with its models pruned to just the one being loaded; native
  // only ever stores the active model; the catalog stays on the API and the
  // UI pages it in for the picker.
  juce::var toneVar;
  juce::String toneJson;  // `toneVar` re-serialized (what the block persists)
};

namespace {

// The engine type a tone requires, from its parsed JSON (`format`, with the
// legacy `platform` fallback). While a tone swap is in flight the block's own
// `type` still describes the *old* engine (which keeps processing until the
// new model is applied), so loads must key off the tone, not the block.
ChainBlockType toneEngineType(const juce::var& toneVar, ChainBlockType fallback) {
  auto* obj = toneVar.getDynamicObject();
  if (obj == nullptr)
    return fallback;
  juce::String format = obj->getProperty("format").toString().toLowerCase();
  if (format.isEmpty())
    format = obj->getProperty("platform").toString().toLowerCase();
  if (format.isEmpty())
    return fallback;
  return format == "nam" ? ChainBlockType::NAM : ChainBlockType::IR;
}

}  // namespace

TONE3000Processor::ParsedTone TONE3000Processor::parseToneForLoading(
    const juce::String& toneJsonString) {
  ParsedTone out;

  juce::var toneVar = juce::JSON::parse(toneJsonString);
  juce::DynamicObject* toneObj = toneVar.getDynamicObject();
  if (toneObj == nullptr) {
    DBG("Tone JSON is not a valid object");
    return out;
  }

  out.toneId = toneObj->getProperty("id");
  // The API renamed `platform` to `format`; fall back to `platform` for tone
  // JSON persisted by older builds.
  juce::String format = toneObj->getProperty("format").toString().toLowerCase();
  if (format.isEmpty())
    format = toneObj->getProperty("platform").toString().toLowerCase();
  juce::var modelsVar = toneObj->getProperty("models");

  if (!modelsVar.isArray() || modelsVar.getArray()->size() == 0) {
    DBG("Tone has no models");
    return out;
  }

  juce::DynamicObject* firstModel = modelsVar.getArray()->getReference(0).getDynamicObject();
  if (firstModel == nullptr) {
    DBG("First model is not a valid object");
    return out;
  }

  out.firstModelId = firstModel->getProperty("id");
  out.modelUrl = firstModel->getProperty("model_url").toString();
  out.modelName = firstModel->getProperty("name").toString();
  out.type = (format == "nam") ? ChainBlockType::NAM : ChainBlockType::IR;

  // Store only the model being loaded; native persists just the active
  // model; the catalog stays on the API. Local tones are the exception:
  // their model list *is* the dropped files (no API to page the others back
  // in from), so it stays whole.
  if (!static_cast<bool>(toneObj->getProperty("local"))) {
    juce::Array<juce::var> prunedModels;
    prunedModels.add(modelsVar.getArray()->getReference(0));
    toneObj->setProperty("models", prunedModels);
  }

  out.toneVar = toneVar;
  out.toneJson = juce::JSON::toString(toneVar);
  out.valid = true;
  return out;
}

juce::var TONE3000Processor::makeToneSummary(const juce::var& toneVar) {
  auto* tone = toneVar.getDynamicObject();
  if (tone == nullptr)
    return {};

  juce::DynamicObject::Ptr out = new juce::DynamicObject();
  out->setProperty("id", tone->getProperty("id"));
  out->setProperty("title", tone->getProperty("title"));
  // Older persisted tone JSON used `platform` instead of `format`.
  juce::var format = tone->getProperty("format");
  if (format.toString().isEmpty())
    format = tone->getProperty("platform");
  out->setProperty("format", format);
  out->setProperty("gear", tone->getProperty("gear"));

  // Drop-loaded local file(s) (see loadLocalTone): no catalog metadata
  // exists, so the UI trims its catalog chrome (share, counts) and feeds the
  // model picker from the summary's model list instead of the API.
  const bool local = static_cast<bool>(tone->getProperty("local"));
  if (local)
    out->setProperty("local", true);

  // Catalog totals for the model picker's "n/N" and the folder stat (only
  // the active model is stored, so the UI can't count the catalog itself).
  // NAM uses the v2-architecture total; IR and other formats use models_count.
  out->setProperty("models_count", tone->getProperty("models_count"));
  out->setProperty("a2_models_count", tone->getProperty("a2_models_count"));
  // Tone-info stats row: downloads, bookmarks, models (same order as the
  // TONE3000 tone card).
  out->setProperty("downloads_count", tone->getProperty("downloads_count"));
  out->setProperty("favorites_count", tone->getProperty("favorites_count"));
  // Signed-in /tones/{id} sync: whether this user has favorited the tone.
  // Omitted when the stored payload predates the field (signed-out loads,
  // older chains) so the UI treats it as unknown rather than false.
  if (tone->hasProperty("is_favorite"))
    out->setProperty("is_favorite", tone->getProperty("is_favorite"));

  // Canonical public page URL (title slug + id); the UI's share action
  // copies it. Skipped when absent (very old stored tone JSON) so the UI
  // never sees a null; it falls back to the plain /tones/{id} path.
  const juce::String url = tone->getProperty("url").toString();
  if (url.isNotEmpty())
    out->setProperty("url", url);

  // Publish time for the creator line's relative timestamp. Omitted when
  // absent (older stored tones) so the UI skips the "· 3d" suffix.
  const juce::String publishedAt = tone->getProperty("published_at").toString();
  if (publishedAt.isNotEmpty())
    out->setProperty("published_at", publishedAt);

  // Only the first image is ever rendered (block artwork).
  juce::Array<juce::var> images;
  if (auto* imgs = tone->getProperty("images").getArray(); imgs != nullptr && !imgs->isEmpty())
    images.add(imgs->getReference(0));
  out->setProperty("images", images);

  // A local folder's own artwork, re-rooted into this machine's stash.
  if (const juce::File artwork = localArtworkFile(tone->getProperty("local_image").toString());
      artwork != juce::File())
    out->setProperty("local_image", juce::URL(artwork).toString(false));

  if (auto* user = tone->getProperty("user").getDynamicObject()) {
    juce::DynamicObject::Ptr u = new juce::DynamicObject();
    u->setProperty("username", user->getProperty("username"));
    u->setProperty("avatar_url", user->getProperty("avatar_url"));
    out->setProperty("user", juce::var(u.get()));
  }

  // Catalog tones store only the active model (see parseToneForLoading /
  // switchModel); the picker pages the full catalog from the API
  // client-side. Local tones store all their models, and the switch call
  // needs each one's stash URL (there is no catalog to fetch it from), so
  // for them model_url ships in the summary too, along with the content hash
  // the UI finds the file's TONE3000 model by.
  juce::Array<juce::var> models;
  if (auto* modelsArr = tone->getProperty("models").getArray()) {
    for (const auto& m : *modelsArr) {
      if (auto* model = m.getDynamicObject()) {
        juce::DynamicObject::Ptr slim = new juce::DynamicObject();
        slim->setProperty("id", model->getProperty("id"));
        slim->setProperty("name", model->getProperty("name"));
        if (local) {
          slim->setProperty("model_url", model->getProperty("model_url"));
          if (model->hasProperty("content_hash"))
            slim->setProperty("content_hash", model->getProperty("content_hash"));
        }
        models.add(juce::var(slim.get()));
      }
    }
  }
  out->setProperty("models", models);

  return out.get();
}

void TONE3000Processor::setToneOnBlock(ChainBlock& block, int toneId, const juce::String& toneJson,
                                       const juce::var& parsedTone) {
  block.toneId = toneId;
  block.toneJson = toneJson;
  block.toneVar = parsedTone;
  block.toneSummary = makeToneSummary(parsedTone);
}

void TONE3000Processor::queueToneLoad(const std::string& blockId, int modelId,
                                      const juce::String& modelUrl,
                                      const juce::String& modelName, ChainBlockType type) {
  struct LoadToneJob : public juce::ThreadPoolJob {
    TONE3000Processor& processor;
    std::string blockId;
    int modelId;
    juce::String modelUrl;
    juce::String modelName;
    ChainBlockType type;

    LoadToneJob(TONE3000Processor& p, const std::string& bid, int mid, const juce::String& url,
                const juce::String& name, ChainBlockType t)
        : ThreadPoolJob("Load Tone"), processor(p), blockId(bid), modelId(mid), modelUrl(url),
          modelName(name), type(t) {}

    JobStatus runJob() override {
      processor.loadToneInBackground(blockId, modelId, modelUrl, modelName, type);
      return jobHasFinished;
    }
  };

  loadingThreadPool.addJob(new LoadToneJob(*this, blockId, modelId, modelUrl, modelName, type),
                           true);
}

// Point `block` at another tone in place: same block id (chain position
// preserved), same user params (enabled/gains/mix). The old engines (and the
// block type they belong to) stay live and keep processing until the new
// model is spliced in by applyPreparedModelToChainBlock (which also stamps
// the new type); `modelLoading` drives the UI's loading state meanwhile.
// The caller queues the load.
void TONE3000Processor::retoneBlock(ChainBlock& block, const ParsedTone& parsed) {
  setToneOnBlock(block, parsed.toneId, parsed.toneJson, parsed.toneVar);
  block.activeModelId = parsed.firstModelId;
  block.modelLoading = true;
  block.loadFailed = false;
  block.modelCache.clear();
}

// A tone block for `parsed`, not yet in a lane and not yet loading its
// model: what loadTone and an audition of an insert slot both land.
std::unique_ptr<ChainBlock> TONE3000Processor::makeToneBlock(const ParsedTone& parsed) {
  // Collision-proof block id (short random ids can collide across
  // long-lived sessions and undo snapshots).
  auto block = std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(), parsed.type);
  setToneOnBlock(*block, parsed.toneId, parsed.toneJson, parsed.toneVar);
  block->activeModelId = parsed.firstModelId;
  // Fresh blocks load at the machine-wide default A2 size; from here on the
  // size is the block's own (setBlockSlimSize, presets, undo).
  block->namSlimSize = namSlimSizeDefault.load();
  block->loaded = false;
  block->modelLoading = true;
  // The only tone-block creation path that doesn't go through
  // applyBlockSettings, so the block's EQ/analyzer meet the chain rate here.
  // An oversampling change while the model is still loading is covered too:
  // prepareChain walks every block in the lane, loading or not.
  prepareBlockForChainRate(*block);
  // The right default mix depends on the model itself (long IR = half wet),
  // which is only known after download; the first successful apply sets it
  // (see applyPreparedModelToChainBlock).
  block->applyDefaultMixOnLoad = true;
  return block;
}

ChainBlock& TONE3000Processor::placeToneBlock(std::unique_ptr<ChainBlock> block,
                                              const std::string& targetInsertId,
                                              std::unique_ptr<ChainBlock>* displaced) {
  ChainBlock& placed = *block;

  // Resolve the slot the tone lands in: the insert the user clicked (looked
  // up across all lanes; ids are globally unique), or the active lane's
  // first insert when the id is stale/absent (chain edited mid-flow, or an
  // older UI that doesn't send one).
  Lane* targetLane = nullptr;
  Lane::iterator slot;
  if (!targetInsertId.empty()) {
    for (auto& l : lanes) {
      auto it = std::find_if(l.begin(), l.end(), [&](const std::unique_ptr<ChainBlock>& b) {
        return isInsertBlock(b) && b->id == targetInsertId;
      });
      if (it != l.end()) {
        targetLane = &l;
        slot = it;
        break;
      }
    }
  }
  if (targetLane == nullptr) {
    targetLane = &activeChain();
    slot = std::find_if(targetLane->begin(), targetLane->end(), isInsertBlock);
  }

  // The tone takes the slot's position; the consumed insert dies here unless
  // the caller keeps it (it has no engines, so destroying it under the lock
  // is fine). Alignment then re-pads the lane, which appends a fresh
  // trailing insert once every minimum slot holds a tone.
  if (slot != targetLane->end()) {
    std::swap(*slot, block);
    if (displaced != nullptr)
      *displaced = std::move(block);
  } else {
    targetLane->push_back(std::move(block));
  }
  alignLaneLengths();
  return placed;
}

std::string TONE3000Processor::addEffect(ChainEffect effect, const std::string& targetInsertId) {
  const auto type = effectBlockType(effect);
  if (type == ChainBlockType::INSERT)
    return {};

  // An open browser may outlive its insert (undo, preset switch, mono).
  // Check before allocating or requesting a fade, then again at the splice.
  const auto canInsert = [&] {
    if (targetInsertId.empty())
      return true;
    for (const auto side : kChainSides) {
      const auto& blocks = lane(side);
      const int slot = slotIndexIn(blocks, targetInsertId);
      if (slot >= 0)
        return laneLive(side) && isInsertBlock(blocks[static_cast<size_t>(slot)]);
    }
    return false;
  };
  {
    juce::ScopedLock lock(chainMutex);
    if (!canInsert())
      return {};
  }

  const auto id = juce::Uuid().toString().toStdString();
  auto block = std::make_unique<ChainBlock>(id, type);
  // Size the delay line before taking the splice lock. The helper below
  // rechecks the live rate and reuses this allocation at the same rate.
  block->effect = std::make_unique<TimeEffects>();
  block->effect->prepare(effect, chainSampleRate());

  ChainEditFade fade(*this);
  juce::ScopedLock lock(chainMutex);
  if (!canInsert())
    return {};
  prepareBlockForChainRate(*block);
  pushChainHistory();
  placeToneBlock(std::move(block), targetInsertId);
  refreshEffectTailLength();
  bumpChainRevision();
  return id;
}

std::string TONE3000Processor::loadTone(const juce::String& toneJsonString,
                                        const std::string& targetInsertId) {
  juce::ScopedLock lock(chainMutex);

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return "";

  pushChainHistory();

  const std::string blockId =
      placeToneBlock(makeToneBlock(parsed), targetInsertId).id;
  DBG("Created tone block: " << parsed.toneId << " (block: " << blockId << ")");
  DBG("Queueing first model for background loading: " << parsed.modelName);

  bumpChainRevision();
  queueToneLoad(blockId, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);

  return blockId;
}

std::string TONE3000Processor::landToneBlock(std::unique_ptr<ChainBlock> block,
                                             const juce::String& side, int index) {
  const std::string newId = block->id;
  Lane& target = *editableLane(side);  // callers checked it is live
  index = juce::jlimit(0, static_cast<int>(target.size()), index);
  if (index < static_cast<int>(target.size()) && isInsertBlock(target[static_cast<size_t>(index)]))
    target[static_cast<size_t>(index)] = std::move(block);  // paste fills the empty tile
  else
    target.insert(target.begin() + index, std::move(block));
  alignLaneLengths();

  bumpChainRevision();
  auto& landed = *findBlockById(newId);
  if (isModel(landed.type))
    queueActiveModelLoad(landed);
  else
    refreshEffectTailLength();
  return newId;
}

std::string TONE3000Processor::duplicateChainBlock(const std::string& sourceBlockId,
                                                   const juce::String& side, int index) {
  // Structural like reorder/move (a whole new block splices into the running
  // chain), so mute-splice instead of relying on one block's wet fade.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  const ChainBlock* source = findBlockById(sourceBlockId);
  if (source == nullptr || source->type == ChainBlockType::INSERT) {
    DBG("duplicateChainBlock: source not a tone block: " << sourceBlockId);
    return "";
  }
  if (editableLane(side) == nullptr) {
    DBG("duplicateChainBlock: the " << side << " lane is not live");
    return "";
  }

  pushChainHistory();

  // The settings ride the same per-block tree the undo/state paths use, so
  // "everything the block remembers" stays defined in exactly one place
  // (serializeBlockSettings/applyBlockSettings: gains, mix, enabled,
  // normalize, A2 size, EQ). Tone identity and model bytes are copied
  // directly: the clone re-loads its model cache-first, so it comes up
  // without a network round trip and sounds identical the moment the engine
  // lands.
  const std::string newId = juce::Uuid().toString().toStdString();
  auto clone = std::make_unique<ChainBlock>(newId, source->type);
  applyBlockSettings(*clone, serializeBlockSettings(*source));
  if (isModel(clone->type)) {
    setToneOnBlock(*clone, source->toneId, source->toneJson, source->toneVar);
    clone->activeModelId = source->activeModelId;
    clone->modelCache = source->modelCache;
    clone->loaded = false;
    clone->modelLoading = true;
    clone->applyDefaultMixOnLoad = false;  // the copied mix is a setting, not a default
  }

  landToneBlock(std::move(clone), side, index);
  DBG("Duplicated block " << sourceBlockId << " -> " << newId << " (" << side << " @ " << index
                          << ")");
  return newId;
}

bool TONE3000Processor::copyChainBlock(const std::string& blockId) {
  juce::ScopedLock lock(chainMutex);

  const ChainBlock* source = findBlockById(blockId);
  if (source == nullptr || source->type == ChainBlockType::INSERT) {
    DBG("copyChainBlock: source not a tone block: " << blockId);
    return false;
  }

  // A self-contained snapshot, not a reference: the same per-block tree the
  // undo/preset paths persist, plus the in-memory model bytes so a later
  // paste comes up offline. Copying never touches the chain, so no history
  // entry; the revision bump only publishes `canPasteBlock` to the UI.
  blockClipboardSettings = serializeBlockSettings(*source);
  blockClipboardModelCache = source->modelCache;

  bumpChainRevision();
  DBG("Copied block " << blockId << " to the block clipboard");
  return true;
}

std::string TONE3000Processor::pasteChainBlock(const juce::String& side, int index) {
  // Structural like duplicate: a whole new block lands in the running chain.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  if (!blockClipboardSettings.isValid()) {
    DBG("pasteChainBlock: clipboard is empty");
    return "";
  }
  if (editableLane(side) == nullptr) {
    DBG("pasteChainBlock: the " << side << " lane is not live");
    return "";
  }

  pushChainHistory();

  // Rebuild from the snapshot the way undo/preset restores do (fresh id: the
  // copied block may still be in the chain, and ids are globally unique).
  // The tone JSON is re-parsed rather than shared so nothing in the live
  // chain can mutate the clipboard behind our back (see switchModel, which
  // edits a block's toneVar in place).
  const std::string newId = juce::Uuid().toString().toStdString();
  const ChainBlockType type =
      chainBlockTypeFromString(blockClipboardSettings.getProperty("type").toString());
  auto block = std::make_unique<ChainBlock>(newId, type);
  applyBlockSettings(*block, blockClipboardSettings);
  if (isModel(block->type)) {
    const juce::String toneJson = blockClipboardSettings.getProperty("toneJson").toString();
    setToneOnBlock(*block, blockClipboardSettings.getProperty("toneId", 0), toneJson,
                   juce::JSON::parse(toneJson));
    block->activeModelId = blockClipboardSettings.getProperty("activeModelId", 0);
    block->modelCache = blockClipboardModelCache;
    block->loaded = false;
    block->modelLoading = true;
    block->applyDefaultMixOnLoad = false;  // the copied mix is a setting, not a default
  }

  landToneBlock(std::move(block), side, index);
  DBG("Pasted clipboard block -> " << newId << " (" << side << " @ " << index << ")");
  return newId;
}

bool TONE3000Processor::swapTone(const std::string& blockId, const juce::String& toneJsonString) {
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || !isModel(block->type)) {
    DBG("swapTone: no model at block: " << blockId);
    return false;
  }

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return false;

  pushChainHistory();

  retoneBlock(*block, parsed);
  DBG("Swapped tone on block " << blockId << " -> tone " << parsed.toneId);

  bumpChainRevision();
  queueToneLoad(blockId, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);

  return true;
}

// #############################
// AUDITION
// #############################
//
// An audition is an ordinary tone block in a lane, so the audio path, the
// background loader, latency and the tail length treat it like any other;
// what sets it apart is that `audition` remembers what the chain holds at
// its position, and every snapshot stores that instead (committedBlock).
// See beginAudition in Processor.h for the contract.

const ChainBlock* TONE3000Processor::committedBlock(const ChainBlock& live) const {
  return audition && audition->blockId == live.id ? audition->committed.get() : &live;
}

std::unique_ptr<ChainBlock> TONE3000Processor::detachCommittedTone(ChainBlock& block) {
  auto committed = std::make_unique<ChainBlock>(block.id, block.type);
  applyBlockSettings(*committed, serializeBlockSettings(block));  // params and EQ
  setToneOnBlock(*committed, block.toneId, block.toneJson, block.toneVar);
  committed->activeModelId = block.activeModelId;
  // The bytes go along: they are what a save embeds meanwhile, and what the
  // tone reloads from if the audition is cancelled.
  committed->modelCache = std::move(block.modelCache);
  block.modelCache.clear();
  return committed;
}

bool TONE3000Processor::beginAudition(const juce::String& toneJsonString,
                                      const std::string& targetId) {
  juce::ScopedLock lock(chainMutex);

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return false;

  ChainBlock* block = audition ? findBlockById(audition->blockId) : nullptr;
  if (block != nullptr) {
    // Already auditioning: the next tone takes over the same block.
    retoneBlock(*block, parsed);
  } else if (ChainBlock* target = findBlockById(targetId);
             target != nullptr && isModel(target->type)) {
    audition = Audition{target->id, detachCommittedTone(*target)};
    retoneBlock(*target, parsed);
    block = target;
  } else {
    std::unique_ptr<ChainBlock> slot;
    block = &placeToneBlock(makeToneBlock(parsed), targetId, &slot);
    audition = Audition{block->id, std::move(slot)};
  }

  bumpChainRevision();
  queueToneLoad(block->id, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);
  return true;
}

bool TONE3000Processor::commitAudition() {
  juce::ScopedLock lock(chainMutex);
  if (!audition)
    return false;
  if (findBlockById(audition->blockId) == nullptr) {
    audition.reset();
    return false;
  }
  // Snapshots still describe the chain from before the audition, which is
  // exactly the undo step choosing this tone should leave behind.
  pushChainHistory();
  audition.reset();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::cancelAudition() {
  std::string blockId;
  bool inPlace = false;
  {
    juce::ScopedLock lock(chainMutex);
    if (!audition)
      return false;
    blockId = audition->blockId;
    inPlace = audition->committed != nullptr &&
              audition->committed->type != ChainBlockType::INSERT;
  }

  // Leaving a slot is a removal: glide the block to bypass before it goes
  // (see removeChainBlock). In place, the returning model hands over engine
  // to engine in the loader instead.
  if (!inPlace)
    requestSwapFadeAndWait(blockId);

  std::unique_ptr<ChainBlock> retired;  // destroyed after the lock (engine teardown)
  {
    juce::ScopedLock lock(chainMutex);
    if (!audition || audition->blockId != blockId)
      return false;  // a restore ended it meanwhile
    Audition ended = std::move(*audition);
    audition.reset();
    bumpChainRevision();

    if (inPlace) {
      ChainBlock* block = findBlockById(blockId);
      if (block == nullptr)
        return false;
      ChainBlock& own = *ended.committed;
      setToneOnBlock(*block, own.toneId, own.toneJson, own.toneVar);
      block->activeModelId = own.activeModelId;
      block->modelCache = std::move(own.modelCache);
      block->loadFailed = false;
      block->modelLoading = true;
      queueActiveModelLoad(*block);  // cache-first: the bytes came back with it
      return true;
    }

    for (auto& l : lanes) {
      auto it = std::find_if(l.begin(), l.end(), [&blockId](const std::unique_ptr<ChainBlock>& b) {
        return b->id == blockId;
      });
      if (it == l.end())
        continue;
      retired = std::move(*it);
      if (ended.committed != nullptr)
        *it = std::move(ended.committed);  // the slot is back, under its own id
      else
        l.erase(it);
      alignLaneLengths();
      refreshIrTailLength();
      break;
    }
  }
  return retired != nullptr;
}

bool TONE3000Processor::refreshToneMetadata(const juce::String& toneJsonString) {
  const juce::var freshVar = juce::JSON::parse(toneJsonString);
  juce::DynamicObject* fresh = freshVar.getDynamicObject();
  if (fresh == nullptr)
    return false;
  const int toneId = fresh->getProperty("id");
  if (toneId == 0)
    return false;

  juce::ScopedLock lock(chainMutex);

  bool changed = false;
  for (auto& l : lanes) {
    for (auto& block : l) {
      if (!isModel(block->type) || block->toneId != toneId)
        continue;
      // Local tones have no catalog behind them; a same-id API tone is a
      // different thing entirely and must never overwrite one.
      if (static_cast<bool>(block->toneVar["local"]))
        continue;

      // Fresh payload wholesale, except the stored models array: native
      // persists only the active model, and queueActiveModelLoad / retry /
      // switchModel resolve the download URL from that entry. The API
      // payload's models list has no such guarantee.
      juce::var mergedVar = freshVar.clone();
      mergedVar.getDynamicObject()->setProperty("models", block->toneVar["models"]);
      const juce::String mergedJson = juce::JSON::toString(mergedVar);
      if (mergedJson == block->toneJson)
        continue;

      setToneOnBlock(*block, toneId, mergedJson, mergedVar);
      changed = true;
    }
  }

  if (changed) {
    DBG("Refreshed metadata for tone " << toneId);
    bumpChainRevision();
  }
  return changed;
}

bool TONE3000Processor::switchModel(const std::string& blockId, int modelId,
                                    const juce::var& modelData) {
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr) {
    DBG("Block not found: " << blockId);
    return false;
  }

  if (!isModel(block->type) || !block->toneVar.isObject()) {
    DBG("Block has no parsed tone metadata");
    return false;
  }

  // Native only stores the *active* model (the catalog lives on the API and
  // the UI pages it in), so the switch always carries the full model object.
  juce::DynamicObject* model = modelData.getDynamicObject();
  if (model == nullptr || static_cast<int>(model->getProperty("id")) != modelId ||
      model->getProperty("model_url").toString().isEmpty()) {
    DBG("switchModel: missing or invalid model data for ID: " << modelId);
    return false;
  }

  const juce::String modelUrl = model->getProperty("model_url").toString();
  const juce::String modelName = model->getProperty("name").toString();

  DBG("Queueing model switch: " << modelName << " (ID: " << modelId << ")");

  pushChainHistory();

  // The new model becomes the tone's sole stored model. Local tones keep
  // their full model list instead (the picked model is already in it; see
  // parseToneForLoading), so only the active id moves.
  if (!static_cast<bool>(block->toneVar["local"])) {
    juce::Array<juce::var> models;
    models.add(modelData);
    block->toneVar.getDynamicObject()->setProperty("models", models);
    block->toneJson = juce::JSON::toString(block->toneVar);
    block->toneSummary = makeToneSummary(block->toneVar);
  }

  // The previous engine keeps processing (loaded stays true) while the new
  // model downloads/prepares; the swap itself is spliced in with a fade.
  block->activeModelId = modelId;
  block->modelLoading = true;
  block->loadFailed = false;
  bumpChainRevision();

  struct SwitchModelJob : public juce::ThreadPoolJob {
    TONE3000Processor& processor;
    std::string blockId;
    int modelId;
    juce::String modelUrl;
    juce::String modelName;

    SwitchModelJob(TONE3000Processor& p, const std::string& bid, int mid,
                  const juce::String& url, const juce::String& name)
        : ThreadPoolJob("Switch Model"), processor(p), blockId(bid), modelId(mid), modelUrl(url),
          modelName(name) {}

    JobStatus runJob() override {
      processor.switchModelInBackground(blockId, modelId, modelUrl, modelName);
      return jobHasFinished;
    }
  };

  loadingThreadPool.addJob(new SwitchModelJob(*this, blockId, modelId, modelUrl, modelName), true);

  return true;
}

bool TONE3000Processor::removeChainBlock(const std::string& blockId) {
  // Removal is bypass, so glide the block's wet mix to bypass first; then
  // detaching it is inaudible. Bounded wait (~one fade; skipped when audio
  // is stopped), on the message thread, imperceptible for a click gesture.
  requestSwapFadeAndWait(blockId, false, true);

  // Detached under the lock, destroyed after releasing it: engine teardown
  // (NAM graph, convolution state) is heavy and the audio thread may be
  // waiting on chainMutex.
  std::unique_ptr<ChainBlock> removed;
  {
    juce::ScopedLock lock(chainMutex);

    for (auto& chain : lanes) {
      auto it = std::find_if(
          chain.begin(), chain.end(),
          [&blockId](const std::unique_ptr<ChainBlock>& block) { return block->id == blockId; });
      if (it != chain.end()) {
        if (isInsertBlock(*it)) {
          DBG("Cannot remove insert block");
          return false;
        }
        pushChainHistory();
        removed = std::move(*it);
        chain.erase(it);
        // Dropping below the baseline grows the row back to it (at the end).
        alignLaneLengths();
        refreshIrTailLength();  // a long-tailed IR may just have left the chain
        bumpChainRevision();
        break;
      }
    }
  }

  if (removed == nullptr) {
    DBG("Failed to remove chain block: " << blockId << " (not found)");
    return false;
  }

  DBG("Removed chain block: " << blockId);
  return true;
}

bool TONE3000Processor::reorderChainBlocks(const std::vector<std::string>& newOrder) {
  // Reordering nonlinear blocks changes the chain's waveform discontinuously
  // (no single block to fade), so mute-splice: glide the chain output to
  // silence, apply, glide back (~25 ms each way; see ChainEditFade).
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  // The lane is inferred from the ids themselves: the order must be a
  // permutation of exactly one lane. (Block ids are unique across lanes.)
  auto isPermutationOf = [](const std::vector<std::unique_ptr<ChainBlock>>& chain,
                            const std::vector<std::string>& order) {
    if (order.empty() || order.size() != chain.size())
      return false;
    std::vector<std::string> chainIds, orderIds = order;
    for (const auto& block : chain)
      chainIds.push_back(block->id);
    std::sort(chainIds.begin(), chainIds.end());
    std::sort(orderIds.begin(), orderIds.end());
    return chainIds == orderIds;
  };

  std::vector<std::unique_ptr<ChainBlock>>* target = nullptr;
  for (auto& l : lanes)
    if (isPermutationOf(l, newOrder)) {
      target = &l;
      break;
    }

  if (target == nullptr) {
    DBG("Failed to reorder chain blocks: order is not a permutation of a lane");
    return false;
  }
  auto& chain = *target;

  pushChainHistory();

  std::vector<std::unique_ptr<ChainBlock>> reorderedBlocks;
  reorderedBlocks.reserve(chain.size());
  std::vector<std::unique_ptr<ChainBlock>> originalBlocks = std::move(chain);

  for (const std::string& blockId : newOrder) {
    auto it = std::find_if(
        originalBlocks.begin(), originalBlocks.end(),
        [&blockId](const std::unique_ptr<ChainBlock>& block) {
          return block && block->id == blockId;
        });
    reorderedBlocks.push_back(std::move(*it));
  }

  chain = std::move(reorderedBlocks);
  alignLaneLengths();
  bumpChainRevision();
  DBG("Successfully reordered chain blocks (including insert block)");
  return true;
}

bool TONE3000Processor::moveBlockToChain(const std::string& blockId, const juce::String& side,
                                         int index) {
  // Cross-lane moves change two lanes at once; mute-splice like reorder.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  Lane* const target = editableLane(side);
  if (target == nullptr) {
    DBG("moveBlockToChain: the " << side << " lane is not live");
    return false;
  }

  // From any other live lane (the Right chain is out of the rig in mono).
  Lane* source = nullptr;
  Lane::iterator it;
  for (const ChainSide candidate : kChainSides) {
    Lane& l = lane(candidate);
    it = std::find_if(l.begin(), l.end(), [&blockId](const std::unique_ptr<ChainBlock>& block) {
      return block && block->id == blockId;
    });
    if (it != l.end()) {
      source = laneLive(candidate) ? &l : nullptr;
      break;
    }
  }
  if (source == nullptr || source == target) {
    DBG("moveBlockToChain: block not found in another live lane: " << blockId);
    return false;
  }
  // Unrouted, each chain keeps its own baseline of empty slots, so a slot
  // moved across would be undone on the spot. On a routed rig the lanes
  // next to a branch or merge point hold exactly what the user puts in
  // them, and an empty slot carried across is how room is made there.
  if (isInsertBlock(*it) && !chainBranch.active && !chainMerge.active) {
    DBG("moveBlockToChain: insert slots stay in their lane");
    return false;
  }

  pushChainHistory();

  auto block = std::move(*it);
  source->erase(it);
  index = juce::jlimit(0, static_cast<int>(target->size()), index);
  target->insert(target->begin() + index, std::move(block));

  alignLaneLengths();

  bumpChainRevision();
  DBG("Moved block " << blockId << " to the " << side << " lane at index " << index);
  return true;
}

// A background download/prepare failed: leave the block unloaded but flip
// loadFailed (with a revision bump) so the UI swaps its loading dots for a
// retry affordance instead of spinning forever.
void TONE3000Processor::markBlockLoadFailed(const std::string& blockId) {
  // The previous engine kept playing during the download; the UI already
  // shows the new tone/model, so on failure the block drops out of
  // processing to match, glided to bypass first, never spliced.
  requestSwapFadeAndWait(blockId);

  juce::ScopedLock lock(chainMutex);
  if (ChainBlock* block = findBlockById(blockId); block && isModel(block->type)) {
    juce::Logger::writeToLog("[ModelLoader] Load failed for block " + juce::String(blockId) +
                             ", showing retry");
    block->loaded = false;
    block->loadFailed = true;
    block->modelLoading = false;
    block->swapFadePending.store(false);  // never leave the block faded out
    bumpChainRevision();
  }
}

// Re-queue the block's active model (retry after a failed download). The
// background loader is cache-first, so this only hits the network for the
// bytes that actually failed to arrive.
bool TONE3000Processor::retryModelLoad(const std::string& blockId) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || !isModel(block->type) || !block->loadFailed)
    return false;

  block->loadFailed = false;
  block->modelLoading = true;
  bumpChainRevision();  // back to the loading state in the UI
  queueActiveModelLoad(*block);
  return true;
}

void TONE3000Processor::loadToneInBackground(const std::string& blockId, int firstModelId,
                                             const juce::String& modelUrl,
                                             const juce::String& modelName, ChainBlockType type) {
  DBG("[Background] Loading tone for block: " << blockId);

  {
    juce::ScopedLock lock(chainMutex);
    const auto* block = findBlockById(blockId);
    if (!block || !isModel(block->type))
      return;
  }
  std::vector<uint8_t> modelData = fetchModelFromUrl(modelUrl);
  if (modelData.empty()) {
    DBG("[Background] Failed to fetch model from URL");
    markBlockLoadFailed(blockId);
    return;
  }

  const juce::String filename =
      modelName + (type == ChainBlockType::NAM ? ".nam" : ".wav");

  double namSlimSize = 0.0;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || !isModel(block->type)) {
      juce::Logger::writeToLog("[Background] Tone load dropped, block not found: " +
                               juce::String(blockId));
      return;
    }

    block->modelCache[firstModelId] = modelData;
    namSlimSize = block->namSlimSize;
  }

  PreparedBlockModel prepared = prepareBlockModelOffThread(type, modelData, filename, namSlimSize);
  const bool applied = prepared.success;

  // A swapped tone's previous engine may still be audibly processing; let
  // the audio thread fade it out before the outcome is applied. On success
  // the wet path mutes in place (the dry input is never exposed, see
  // ChainBlock.h); on failure the block is dropped from processing, so it
  // glides to bypass, which is what plays afterwards.
  requestSwapFadeAndWait(blockId, prepared.success);

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || !isModel(block->type)) {
      DBG("[Background] Block not found after prepare: " << blockId);
      return;
    }

    if (!applied)
      block->modelCache.erase(firstModelId);

    if (block->activeModelId != firstModelId) {
      // Superseded by a newer switch/swap while this one loaded; that job
      // owns the block's loading state now; just make sure the block isn't
      // left faded out.
      block->swapFadePending.store(false);
      return;
    }

    applyPreparedModelToChainBlock(*block, type, prepared);
  }
  // `prepared` now holds the block's *previous* engines (if any); they are
  // destroyed here, after the lock; teardown is too heavy to hold it.

  if (applied) {
    DBG("[Background] Successfully loaded tone for block: " << blockId);
  }
}

void TONE3000Processor::switchModelInBackground(const std::string& blockId, int modelId,
                                                const juce::String& modelUrl,
                                                const juce::String& modelName) {
  DBG("[Background] Switching model for block: " << blockId << " to model ID: " << modelId);

  std::vector<uint8_t> modelData;
  bool needsFetch = false;
  ChainBlockType blockTypeForPrepare = ChainBlockType::NAM;
  double namSlimSize = 0.0;

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || !isModel(block->type)) {
      juce::Logger::writeToLog("[Background] Load dropped, block not found: " + juce::String(blockId));
      return;
    }

    if (block->activeModelId != modelId) {
      juce::Logger::writeToLog("[Background] Load for model " + juce::String(modelId) +
                               " superseded before it started (block " + juce::String(blockId) + ")");
      return;
    }

    // Key the prepare off the *tone's* format, not block->type: during an
    // in-flight tone swap the block keeps its previous type (that engine is
    // still processing) while this job builds the new tone's engine.
    blockTypeForPrepare = toneEngineType(block->toneVar, block->type);
    namSlimSize = block->namSlimSize;
    auto cacheIt = block->modelCache.find(modelId);

    if (cacheIt != block->modelCache.end()) {
      DBG("[Background] Using cached model data");
      modelData = cacheIt->second;
    } else {
      needsFetch = true;
    }
  }

  if (needsFetch) {
    DBG("[Background] Fetching model from URL: " << modelUrl);
    modelData = fetchModelFromUrl(modelUrl);

    if (modelData.empty()) {
      DBG("[Background] Failed to fetch model from URL");
      markBlockLoadFailed(blockId);
      return;
    }
  } else {
    // Local-model stash upkeep for cache-hit loads (fetches do their own in
    // fetchModelFromUrl); no-op for catalog URLs.
    refreshLocalStashCopy(modelUrl, modelData);
  }

  const juce::String filename =
      modelName + (blockTypeForPrepare == ChainBlockType::NAM ? ".nam" : ".wav");

  PreparedBlockModel prepared =
      prepareBlockModelOffThread(blockTypeForPrepare, modelData, filename, namSlimSize);
  const bool applied = prepared.success;

  // The outgoing model keeps processing until this moment; fade it out on
  // the audio thread so the outcome can't click. On success the wet path
  // mutes in place (an engine swap must never expose the block's dry input:
  // at 100% mix that's a burst of the un-cabbed/un-ampped signal, see
  // ChainBlock.h); on a failed prepare the block is dropped, so it glides
  // to bypass instead.
  requestSwapFadeAndWait(blockId, prepared.success);

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || !isModel(block->type)) {
      DBG("[Background] Block was removed during fetch/install");
      return;
    }

    // States saved before the HTTP status check carry cached error bodies.
    if (!applied)
      block->modelCache.erase(modelId);
    else if (needsFetch)
      block->modelCache[modelId] = modelData;

    if (block->activeModelId != modelId) {
      // Superseded by a newer switch/swap while this one downloaded; that
      // job owns the block's loading state now. The bytes stay cached above.
      block->swapFadePending.store(false);
      return;
    }

    applyPreparedModelToChainBlock(*block, blockTypeForPrepare, prepared);
  }
  // `prepared` now holds the block's *previous* engines (if any); they are
  // destroyed here, after the lock; teardown is too heavy to hold it.

  if (applied) {
    DBG("[Background] Successfully switched to model ID: " << modelId);
  }
}

// Promote a settled continuous gesture (knob/EQ drag) into a real revision
// bump. Mid-gesture edits only record a timestamp (deferredRevisionBump);
// once the gesture has been quiet for kGestureSettleMs the next revision
// check converges everyone on the final values with a single full resync.
// Called by the editor's push timer and by getChainState.
juce::uint32 TONE3000Processor::getCurrentChainRevision() const {
  // A continuous pedal sweep never settles like a local knob gesture.
  // Show its position up to ten times a second, with no clock on the audio thread.
  if (pitchPedalChanged.load(std::memory_order_relaxed)) {
    const auto now = juce::Time::getMillisecondCounter();
    if (now - lastPedalUpdateMs.load() >= 100 && pitchPedalChanged.exchange(false)) {
      lastPedalUpdateMs.store(now);
      bumpChainRevision();
    }
  }
  if (const auto pendingAt = pendingParamBumpAt.load(); pendingAt != 0 &&
      juce::Time::currentTimeMillis() - pendingAt >= kGestureSettleMs) {
    pendingParamBumpAt.store(0);
    bumpChainRevision();
  }
  return chainRevision.load();
}

juce::var TONE3000Processor::getChainState(int knownRevision) const {
  // Per-block copy of everything the payload needs. juce::String and
  // juce::var are refcounted, so a row copy is a handful of pointer bumps.
  // The DynamicObject building (hash-map inserts, many small allocations)
  // is deferred until after chainMutex is released, so a UI resync
  // can't stall the audio thread on lock contention.
  struct BlockRow {
    juce::String id;
    bool isInsert = false;
    ChainEffect effect = ChainEffect::none;
    EffectParams effectParams;
    juce::var toneSummary;
    int toneId = 0;
    int activeModelId = 0;
    bool loaded = false, loadFailed = false, modelLoading = false, irLong = false;
    bool hasInputDbu = false, hasOutputDbu = false;
    double inputDbu = 0.0, outputDbu = 0.0;
    bool enabled = true, normalize = true;
    double slimSize = 0.0;
    float inputGain = 0.5f, outputGain = 0.5f, mix = 1.0f;
    juce::var eq;
    bool rtFailed = false;
    juce::String irImage;  // loaded IR blocks only
  };

  juce::uint32 revision = 0;
  std::vector<BlockRow> left, right, head, tail;
  bool stereo = false, canUndo = false, canRedo = false, branched = false, merged = false,
       mergeMono = false;
  bool canPaste = false, atDefault = false, stereoReturn = false;
  std::string auditionBlockId;
  juce::String presetId, presetName, activeSide;

  {
    juce::ScopedLock lock(chainMutex);

    // Read under the lock so the revision always matches the snapshot:
    // mutators bump the revision while holding chainMutex too. (Also promotes
    // any settled gesture edit into a bump.)
    revision = getCurrentChainRevision();

    // Cheap early-out for the UI poll loop when nothing changed.
    if (knownRevision >= 0 && static_cast<juce::uint32>(knownRevision) == revision) {
      juce::DynamicObject::Ptr unchanged = new juce::DynamicObject();
      unchanged->setProperty("revision", static_cast<int>(revision));
      unchanged->setProperty("unchanged", true);
      return unchanged.get();
    }

    stereo = stereoEnabled.load();

    // What a loaded IR block does with its file, by the audio loop's rule
    // (useStereoIr in processLane). The first mono reason wins.
    const bool stereoOut = stereoOutputDetected.load();
    const bool dualMono = dualMonoEngaged();
    // `onChain`: the block runs on one channel of a stereo rig (a chain or
    // the head), not on the whole buffer (a mono rig, or the tail's bus).
    auto irImageOf = [&](const ChainBlock& block, bool namAfter, bool onChain) {
      if (block.irNumChannels < 2 || block.convolverStereo == nullptr)
        return "mono-file";
      if (!stereoOut)
        return "mono-output";
      if (onChain)
        return "mono-stereo-chains";
      if (dualMono)
        return "mono-dual-mono";
      if (namAfter)
        return "mono-nam-after";
      return block.irStereoEnabled ? "stereo" : "mono-user";
    };

    auto copyLane = [&](ChainSide side, std::vector<BlockRow>& out) {
      const Lane& l = lane(side);
      const bool onChain = stereo && side != ChainSide::Tail;
      // The same NAM level context the audio loop uses (processLane).
      const int lastNamIndex = midChainLimit(side);

      out.reserve(l.size());
      for (int i = 0; i < static_cast<int>(l.size()); ++i) {
        const auto& block = l[i];
        BlockRow row;
        row.id = juce::String(block->id);
        // Drain the audio thread's failure flag; the RT path can't build
        // strings or write logs, so it gets reported below, outside the lock.
        row.rtFailed = block->rtProcessingFailed.exchange(false);
        if (block->type == ChainBlockType::INSERT) {
          row.isInsert = true;
          out.push_back(std::move(row));
          continue;
        }
        row.effect = chainEffect(block->type);
        row.effectParams = block->effectParams;
        row.toneSummary = block->toneSummary;
        row.toneId = block->toneId;
        row.activeModelId = block->activeModelId;
        row.loaded = block->loaded;
        row.loadFailed = block->loadFailed;
        row.modelLoading = block->modelLoading;
        row.irLong = block->type == ChainBlockType::IR && block->irIsLong;
        if (block->type == ChainBlockType::IR && block->loaded && block->convolverMono != nullptr) {
          row.irImage = irImageOf(*block, i < lastNamIndex, onChain);
          stereoReturn = stereoReturn || (block->enabled && row.irImage == "stereo");
        } else if (block->type == ChainBlockType::NAM && block->loaded && block->enabled &&
                   block->mixNormalized == 1.0f) {
          // As in processLane, a partially dry amp still passes the stereo return.
          stereoReturn = false;
        } else if (block->effect && block->loaded && block->enabled && block->mixNormalized > 0 &&
                   stereoOut && !onChain && !dualMono) {
          // Phase is only exposed on modulation effects. Pitch and tape
          // echo preserve an existing image but cannot widen a mono source.
          const auto& p = row.effectParams;
          if (row.effect == ChainEffect::reverb)
            stereoReturn = p.fxWidth > 0 || (stereoReturn && block->mixNormalized < 1.0f);
          else if ((row.effect == ChainEffect::delay && p.fxPingPong > 0) ||
                   (p.fxStereo > 0 && p.fxDepth > 0))
            stereoReturn = true;
        }
        // NAM calibration metadata off the loaded engine, absent when the
        // model carries none. Non-finite values never ship: the DSP rejects
        // them and JSON (presets) can't carry them.
        if (block->type == ChainBlockType::NAM && block->namEngine != nullptr) {
          if (block->namEngine->hasInputLevel() &&
              std::isfinite(block->namEngine->getInputLevel())) {
            row.hasInputDbu = true;
            row.inputDbu = block->namEngine->getInputLevel();
          }
          if (block->namEngine->hasOutputLevel() &&
              std::isfinite(block->namEngine->getOutputLevel())) {
            row.hasOutputDbu = true;
            row.outputDbu = block->namEngine->getOutputLevel();
          }
        }
        row.enabled = block->enabled;
        row.normalize = block->normalizeEnabled;
        row.slimSize = block->namSlimSize;
        row.inputGain = block->inputGainNormalized;
        row.outputGain = block->outputGainNormalized;
        row.mix = block->mixNormalized;
        row.eq = block->eq.toVar();
        out.push_back(std::move(row));
      }
    };

    branched = chainBranch.active;
    merged = chainMerge.active;
    if (branched)
      copyLane(ChainSide::Head, head);
    copyLane(ChainSide::Left, left);
    if (stereo)
      copyLane(ChainSide::Right, right);
    if (merged)
      copyLane(ChainSide::Tail, tail);

    canUndo = chainHistory.canUndo();
    canRedo = chainHistory.canRedo();
    if (audition)
      auditionBlockId = audition->blockId;
    canPaste = blockClipboardSettings.isValid();
    atDefault = isChainAtDefault();
    presetId = activePresetId;
    presetName = activePresetName;
    if (merged)
      mergeMono = !stereo || !stereoOut || mergeTailHasNam();
    activeSide = chainSideName(activeEditSide());
  }

  // Lock released; build the payload.
  auto serializeChain = [](const std::vector<BlockRow>& rows) {
    juce::Array<juce::var> chainArray;
    for (const auto& row : rows) {
      if (row.rtFailed)
        juce::Logger::writeToLog("[NAM] Processing failed for block " + row.id +
                                 "; block disabled");

      juce::DynamicObject::Ptr item = new juce::DynamicObject();
      item->setProperty("blockId", row.id);

      if (row.isInsert) {
        item->setProperty("kind", "insert");
        chainArray.add(juce::var(item.get()));
        continue;
      }

      if (row.effect != ChainEffect::none) {
        item->setProperty("kind", "effect");
        item->setProperty("effect", effectToString(row.effect));
      } else {
        item->setProperty("kind", "tone");

        // Slim tone summary, nested (not spread) so runtime fields never
        // collide with tone fields. Built once when the tone was set (see
        // makeToneSummary) and shipped by reference.
        juce::var toneVar = row.toneSummary;
        if (!toneVar.isObject()) {
          // Corrupt toneJson: emit a minimal stand-in so the UI's `tone`
          // field is always an object.
          juce::DynamicObject::Ptr fallback = new juce::DynamicObject();
          fallback->setProperty("id", row.toneId);
          fallback->setProperty("title", "Tone " + juce::String(row.toneId));
          fallback->setProperty("models", juce::Array<juce::var>());
          toneVar = juce::var(fallback.get());
        }
        item->setProperty("tone", toneVar);

        item->setProperty("activeModelId", row.activeModelId);
      }
      item->setProperty("loaded", row.loaded);
      item->setProperty("loadFailed", row.loadFailed);
      item->setProperty("modelLoading", row.modelLoading);
      // Long (reverb-like) IR: drives the UI's Mix knob default/Alt-click
      // reset and the Out knob help (long IRs carry no -18 dB pad).
      item->setProperty("irLong", row.irLong);
      // How an IR block runs its file: "stereo", or "mono-<why>". The block
      // card shows it and offers the stereo/mono choice where there is one.
      if (row.irImage.isNotEmpty())
        item->setProperty("irImage", row.irImage);

      if (row.hasInputDbu)
        item->setProperty("inputLevelDbu", row.inputDbu);
      if (row.hasOutputDbu)
        item->setProperty("outputLevelDbu", row.outputDbu);

      juce::DynamicObject::Ptr params = new juce::DynamicObject();
      params->setProperty("enabled", row.enabled);
      params->setProperty("normalize", row.normalize);
      params->setProperty("slimSize", row.slimSize);
      params->setProperty("inputGain", row.inputGain);
      params->setProperty("outputGain", row.outputGain);
      params->setProperty("mix", row.mix);
      params->setProperty("eq", row.eq);
      for (const auto& c : effectControls(row.effect))
        params->setProperty(c.key, row.effectParams.*c.member);
      item->setProperty("params", juce::var(params.get()));

      chainArray.add(juce::var(item.get()));
    }
    return chainArray;
  };

  juce::DynamicObject::Ptr state = new juce::DynamicObject();
  state->setProperty("revision", static_cast<int>(revision));
  state->setProperty("chain", serializeChain(left));
  if (stereo)
    state->setProperty("chainRight", serializeChain(right));
  // The shared lanes; each present exactly when its routing (`branch`,
  // `merge`) is.
  if (branched)
    state->setProperty("chainHead", serializeChain(head));
  if (merged)
    state->setProperty("chainTail", serializeChain(tail));
  // History flags ride along with the chain state: they only ever change
  // together with a revision bump (mutation, undo/redo or a state load).
  state->setProperty("canUndo", canUndo);
  state->setProperty("canRedo", canRedo);
  // Whether the in-app block clipboard holds a copied block (Paste enabled
  // on insert slots). The clipboard snapshot is self-contained, so this
  // stays true across preset switches and after the source block is gone.
  state->setProperty("canPasteBlock", canPaste);
  // True when nothing distinguishes this state from a fresh instance (see
  // isChainAtDefault); the top bar's New button greys out on it.
  state->setProperty("atDefault", atDefault);
  if (presetId.isNotEmpty()) {
    juce::DynamicObject::Ptr preset = new juce::DynamicObject();
    preset->setProperty("id", presetId);
    preset->setProperty("name", presetName);
    state->setProperty("preset", juce::var(preset.get()));
  }
  state->setProperty("stereoEnabled", stereo);
  // The block playing an auditioned tone, while one is up (see
  // beginAudition): a tone block of the lanes below that is not part of the
  // chain until it is committed.
  if (!auditionBlockId.empty())
    state->setProperty("auditionBlockId", juce::String(auditionBlockId));
  // Routing. `branch`: `chainHead` holds the blocks ahead of the branch
  // point, which feed both chains. `merge`: `chainTail` holds the blocks
  // after the merge point; `mono` says the chains are summed to one signal
  // there (a NAM in the tail, or a mono rig) instead of placed on a stereo
  // bus by the pans. Both are objects so they can grow fields.
  if (branched)
    state->setProperty("branch", juce::var(new juce::DynamicObject()));
  if (merged) {
    juce::DynamicObject::Ptr merge = new juce::DynamicObject();
    merge->setProperty("mono", mergeMono);
    state->setProperty("merge", juce::var(merge.get()));
  }
  state->setProperty("activeSide", activeSide);
  // True when a real stereo source feeds the plugin (stereo host bus or a
  // stereo standalone input device); drives the faceplate input-mode button
  // and the dual input meters.
  state->setProperty("stereoInput", stereoInputDetected.load());
  // Output-side twin: false on a mono rig (mono host bus, or a one-channel
  // standalone output device). Spread is idle then (the UI greys it out),
  // and stereo chains are summed to mono (see processImageStage): the UI
  // dims the pans and shows the MONO chip on the pan rail.
  state->setProperty("stereoOutput", stereoOutputDetected.load());
  // True in the standalone app; gates standalone-only settings.
  state->setProperty("standalone", isStandalone());
  state->setProperty("inputMode", inputModeToString(getInputMode()));
  // True while dual mono is actually running (mode selected on a mono chain
  // with a stereo source *and* a stereo rig; see dualMonoEngaged). The UI
  // shows stereo output meters and the Balance control, and dims Spread.
  state->setProperty("dualMonoActive", dualMonoEngaged());
  // Spread's placement on a mono chain: before the chain (two voices, one
  // per side of the double) or after it (see setSpreadPre).
  state->setProperty("spreadPre", isSpreadPre());
  // Keep the existing meter key for both stereo IR and effect returns.
  state->setProperty("stereoIrActive", stereoReturn);
  // Machine-wide settings ride this payload because they change together
  // with a revision bump, like everything else Settings displays.
  state->setProperty("namSlimSizeDefault", namSlimSizeDefault.load());
  state->setProperty("multiCore", multiCoreEnabled.load());
  // The EQ editor mirrors the biquad math client-side; block EQs run in the
  // chain domain, so the drawn curve must use the live chain rate (48 kHz x
  // oversampling factor), not the host rate (see ChainDomain.h).
  state->setProperty("sampleRate", chainSampleRate());
  return state.get();
}

juce::var TONE3000Processor::getMeterLevels() const {
  juce::DynamicObject::Ptr root = new juce::DynamicObject();
  // Main meters ship as [L, R] pairs (mono sources report L == R). The UI
  // store derives the combined mono value as max(L, R).
  auto channelPair = [](float l, float r) {
    juce::Array<juce::var> pair;
    pair.add(l);
    pair.add(r);
    return juce::var(pair);
  };
  root->setProperty("input", channelPair(inputMeterLevelL.load(), inputMeterLevelR.load()));
  root->setProperty("output", channelPair(outputMeterLevelL.load(), outputMeterLevelR.load()));
  // Audio-callback load as a 0..1 proportion (the hint bar shows it as a %).
  root->setProperty("cpu", loadMeasurer.getLoadAsProportion());
  // Stereo-image output correlation (-1..1, 1 when the engine is idle) for
  // the mono-compatibility meter: whichever image engine the mode runs
  // (Spread in mono, the Align deck in stereo; on a merged rig Align runs
  // at the merge point). Riding this poll costs no extra call.
  juce::DynamicObject::Ptr blocks = new juce::DynamicObject();
  {
    // Meter values are atomics; the lock only guards chain iteration and
    // the routing state. Hold time is a few property writes, so contention
    // with the audio thread is negligible even at per-frame polling rates.
    juce::ScopedLock lock(chainMutex);
    root->setProperty("correlation", !stereoEnabled.load()    ? spreadCorrelation.value()
                                     : mergeMixing() ? mergeMixer.correlation()
                                                            : stereoOffset.correlation());
    for (const auto& chain : lanes) {
      for (const auto& block : chain) {
        if (block->type == ChainBlockType::INSERT)
          continue;
        juce::DynamicObject::Ptr levels = new juce::DynamicObject();
        levels->setProperty("in", block->inputMeterDb.load());
        // "out" is the louder channel; "outLR" keeps the two apart.
        const float outL = block->outputMeterDbL.load(), outR = block->outputMeterDbR.load();
        levels->setProperty("out", std::max(outL, outR));
        levels->setProperty("outLR", channelPair(outL, outR));
        blocks->setProperty(juce::String(block->id), juce::var(levels.get()));
      }
    }
  }
  root->setProperty("blocks", juce::var(blocks.get()));
  return root.get();
}

// ####################
// STEREO MODE
// ####################
void TONE3000Processor::setStereoMode(bool enabled) {
  // Mono ↔ stereo rewires the whole routing (one chain on both channels ↔
  // two independent lanes) with no single block to fade, so mute-splice like
  // reorder. Cheap early-out first: no fade when nothing changes.
  if (stereoEnabled.load() == enabled)
    return;

  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  if (stereoEnabled.load() == enabled)
    return;

  pushChainHistory();

  auto& right = lane(ChainSide::Right);
  stereoEnabled.store(enabled);

  if (!enabled)
    pendingAddSide = ChainSide::Left;

  // The routing and the shared lanes stay as they are: mono mode plays the
  // Left path through the same rig. The tail's baseline counts the chains
  // the mode shows.
  alignLaneLengths();
  enforceBranchInputMode();

  // Make sure the right chain's engines are ready to run in the chain domain.
  if (enabled)
    prepareChain(right);

  // Dual mono only applies to a mono chain, so with it selected the mode
  // switch moves the NAM voice requirement (see wantedNamVoices): rebuild
  // the engines and hold this fade until they land, like a preset load.
  if (requeueNamEnginesForVoiceCount())
    editFade.releaseWhenChainLoadsSettle();

  bumpChainRevision();
  DBG("Stereo mode " << (enabled ? "enabled" : "disabled"));
}

// ####################
// CHAIN ROUTING
// ####################

// Give every lane its shape for the routing. On screen the rig is rows of
// slots in three sections: the head, the chains side by side, the tail.
//
//  - A shared lane without its routing (a stale restore) would be
//    unreachable: its blocks go back to their home chain.
//  - A row always ends in the baseline of free slots (normalizeLaneInserts),
//    counted against the columns ahead of it. That is the tail on a merged
//    rig, the chains otherwise.
//  - The lanes ahead of the last one (the head; the chains of a merged rig)
//    hold exactly what the user put in them, and at least one slot: an
//    empty one is a dry path. Nothing is added to or trimmed from them, so
//    a branch or merge point sits straight against their end blocks, and
//    an empty slot dragged in stays where it was dropped.
//
// Pure bookkeeping: callers own history/revision/fade.
void TONE3000Processor::alignLaneLengths() {
  Lane& head = lane(ChainSide::Head);
  Lane& left = lane(ChainSide::Left);
  Lane& right = lane(ChainSide::Right);
  Lane& tail = lane(ChainSide::Tail);

  if (!chainBranch.active && !head.empty()) {
    // A head that held no tone was only its one empty slot: nothing to
    // return, and the home chain keeps its own slots where they are.
    if (!std::all_of(head.begin(), head.end(), isInsertBlock)) {
      Lane& home = lane(chainBranch.home);
      home.insert(home.begin(), std::make_move_iterator(head.begin()),
                  std::make_move_iterator(head.end()));
    }
    head.clear();
  }
  if (!chainMerge.active && !tail.empty()) {
    Lane& home = lane(chainMerge.home);
    home.insert(home.end(), std::make_move_iterator(tail.begin()),
                std::make_move_iterator(tail.end()));
    tail.clear();
  }

  const auto keepOneSlot = [](Lane& l) {
    if (l.empty())
      l.push_back(makeInsertBlock());
  };
  if (chainBranch.active)
    keepOneSlot(head);
  const int headColumns = static_cast<int>(head.size());

  if (!chainMerge.active) {
    normalizeLaneInserts(left, headColumns);
    normalizeLaneInserts(right, headColumns);
    return;
  }
  keepOneSlot(left);
  keepOneSlot(right);
  const size_t chainColumns = stereoEnabled.load() ? std::max(left.size(), right.size()) : left.size();
  normalizeLaneInserts(tail, headColumns + static_cast<int>(chainColumns));
}

// Make a routing: stereo mode, on a slot of the Left or the Right chain,
// while the rig has none of that kind. A branch takes that chain's blocks
// up to and including the slot into the head; a merge takes the blocks
// past the slot into the tail.
bool TONE3000Processor::setSharedLane(SharedLane& shared, ChainSide laneSide,
                                      const juce::String& side, const std::string& afterBlockId) {
  // Rerouting the chains is structural (no single block to fade), so
  // mute-splice like reorder.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  const auto home = chainSideFromName(side);
  const bool onChain = home == ChainSide::Left || home == ChainSide::Right;
  const int afterIdx =
      stereoEnabled.load() && onChain ? slotIndexIn(lane(*home), afterBlockId) : -1;
  if (shared.active || afterIdx < 0) {
    DBG("Routing rejected: already set, or not a slot of a chain in stereo mode");
    return false;
  }

  pushChainHistory();

  Lane& chain = lane(*home);
  Lane& sharedBlocks = lane(laneSide);
  const auto cut = chain.begin() + afterIdx + 1;
  if (laneSide == ChainSide::Head) {
    sharedBlocks.assign(std::make_move_iterator(chain.begin()), std::make_move_iterator(cut));
    chain.erase(chain.begin(), cut);
  } else {
    sharedBlocks.assign(std::make_move_iterator(cut), std::make_move_iterator(chain.end()));
    chain.erase(cut, chain.end());
    // The merge sits straight against both chains' last blocks: the free
    // slots they ended in are the tail's from here on.
    for (const ChainSide s : {ChainSide::Left, ChainSide::Right}) {
      Lane& l = lane(s);
      while (l.size() > 1 && isInsertBlock(l.back()))
        l.pop_back();
    }
  }
  shared = {true, *home};
  alignLaneLengths();
  enforceBranchInputMode();

  bumpChainRevision();
  DBG("Chains " << (laneSide == ChainSide::Head ? "branched" : "merged") << " after block "
                << afterBlockId << " of the " << side << " chain");
  return true;
}

bool TONE3000Processor::setChainBranch(const juce::String& side,
                                       const std::string& afterBlockId) {
  return setSharedLane(chainBranch, ChainSide::Head, side, afterBlockId);
}

bool TONE3000Processor::setChainMerge(const juce::String& side,
                                      const std::string& afterBlockId) {
  return setSharedLane(chainMerge, ChainSide::Tail, side, afterBlockId);
}

// Shared by the two clear calls: the shared lane's blocks return to their
// home chain (alignLaneLengths moves them).
bool TONE3000Processor::clearSharedLane(SharedLane& shared, ChainSide laneSide) {
  {
    juce::ScopedLock lock(chainMutex);
    if (!shared.active || !stereoEnabled.load())
      return false;  // nothing to clear: no fade, no history entry
  }

  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);
  if (!shared.active || !stereoEnabled.load())
    return false;

  pushChainHistory();
  shared.active = false;
  if (pendingAddSide == laneSide)
    pendingAddSide = shared.home;
  alignLaneLengths();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::clearChainBranch() {
  return clearSharedLane(chainBranch, ChainSide::Head);
}

bool TONE3000Processor::clearChainMerge() {
  return clearSharedLane(chainMerge, ChainSide::Tail);
}

void TONE3000Processor::setActiveEditChain(const juce::String& side) {
  juce::ScopedLock lock(chainMutex);
  if (const auto named = chainSideFromName(side))
    pendingAddSide = *named;
  bumpChainRevision();
}

bool TONE3000Processor::swapChains() {
  // Both chains change output channel at once; mute-splice like reorder.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  if (!stereoEnabled.load())
    return false;

  pushChainHistory();
  // Insert slots travel with their lane (ids are lane-agnostic UUIDs, so
  // global uniqueness is preserved); each lane's slot invariant moves
  // wholesale with its blocks.
  std::swap(lane(ChainSide::Left), lane(ChainSide::Right));

  // The shared lanes stay where they are; only their home chains moved.
  chainBranch.home = otherSide(chainBranch.home);
  chainMerge.home = otherSide(chainMerge.home);
  alignLaneLengths();

  // Polarity flips describe the captures, so they travel with their lanes
  // (pans stay put: they're image placement, not chain state).
  auto* invLeft = parameters.getParameter("chainInvertLeft");
  auto* invRight = parameters.getParameter("chainInvertRight");
  if (invLeft != nullptr && invRight != nullptr && invLeft->getValue() != invRight->getValue()) {
    const float left = invLeft->getValue();
    invLeft->setValueNotifyingHost(invRight->getValue());
    invRight->setValueNotifyingHost(left);
  }

  bumpChainRevision();
  DBG("Swapped Left/Right chains");
  return true;
}

bool TONE3000Processor::setBlockParam(const std::string& blockId, const juce::String& param,
                                      double value) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  // Validate before recording history, so failed calls never leave an entry.
  auto settings = block->effectParams;
  const bool editEffect = setEffectParam(settings, chainEffect(block->type), param, value);
  const bool isContinuous = editEffect || param == "inputGain" || param == "outputGain" || param == "mix";
  const bool isKnown = std::isfinite(value) && (isContinuous || param == "enabled" ||
                                                (param == "normalize" && isModel(block->type)));
  if (!isKnown) {
    DBG("setBlockParam: unknown param: " << param);
    return false;
  }

  // Continuous params coalesce a whole knob drag into one undo step.
  pushChainHistory(isContinuous ? "param:" + juce::String(blockId) + ":" + param
                                : juce::String());

  if (editEffect) {
    if (param == "fxPedal")
      midiMapper.discardPendingPedals([&](const MidiMapper::PitchPedalMove& move) {
        return blockAtPosition(move.blockIndex, move.rightLane) == block;
      });
    block->effectParams = settings;
    refreshEffectTailLength();
  } else if (param == "enabled") {
    block->enabled = value > 0.5;
    if (block->effect)
      refreshEffectTailLength();
  } else if (param == "normalize") {
    block->normalizeEnabled = value > 0.5;
  } else if (param == "inputGain") {
    block->inputGainNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  } else if (param == "outputGain") {
    block->outputGainNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  } else if (param == "mix") {
    block->mixNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  }

  // Continuous drags settle into one bump after the gesture ends; discrete
  // toggles resync immediately.
  if (isContinuous)
    deferredRevisionBump();
  else
    bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockSlimSize(const std::string& blockId, double slimSize) {
  slimSize = juce::jlimit(0.0, 1.0, slimSize);

  // Cheap early-out first: no fade (and no history entry) when nothing
  // changes.
  {
    juce::ScopedLock lock(chainMutex);
    const ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::NAM) {
      DBG("setBlockSlimSize: not a NAM block: " << blockId);
      return false;
    }
    if (block->namSlimSize == slimSize)
      return true;
  }

  // Retiering swaps the running engine's weights discontinuously and can
  // prewarm the new submodel while holding chainMutex, so mute-splice like
  // a structural edit; the fade keeps the audio thread off the lock (see
  // processBlock's try-lock) while the swap runs.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type != ChainBlockType::NAM)
    return false;
  if (block->namSlimSize == slimSize)
    return true;

  pushChainHistory();
  block->namSlimSize = slimSize;
  // A still-loading block only records the size here: the in-flight prepare
  // read the old value, and applyPreparedModelToChainBlock re-asserts the
  // block's size when that engine lands.
  if (block->namEngine != nullptr)
    block->namEngine->setSlimmableSize(slimSize);

  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockIrStereo(const std::string& blockId, bool stereo) {
  {
    juce::ScopedLock lock(chainMutex);
    const ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::IR)
      return false;
    if (block->irStereoEnabled == stereo)
      return true;
  }

  // The two convolvers differ on the right channel, so switching mid-signal
  // would click: mute-splice like a structural edit.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type != ChainBlockType::IR)
    return false;
  if (block->irStereoEnabled == stereo)
    return true;

  pushChainHistory();
  block->irStereoEnabled = stereo;
  // The convolver coming back in last ran a while ago; drop its old tail.
  block->resetIr();

  bumpChainRevision();
  return true;
}

ChainBlock* TONE3000Processor::blockAtPosition(int position, bool rightLane) {
  int seen = 0;
  for (const auto side : {ChainSide::Head, rightLane ? ChainSide::Right : ChainSide::Left, ChainSide::Tail})
    for (const auto& block : lane(side))
      if (block->type != ChainBlockType::INSERT && seen++ == position)
        return block.get();
  return nullptr;
}

bool TONE3000Processor::toggleBlockPower(int position, bool rightLane) {
  // The Right chain only processes in stereo mode; a mapped right-block
  // stomp outside it must not edit chain state the user can't see.
  if (rightLane && !isStereoMode())
    return false;

  // Resolve the position to a block id under the lock, then route through
  // setBlockParam so a MIDI stomp is exactly a UI power click: undoable,
  // revision-bumped, same validation. Positions count the tone blocks of
  // that side's signal path: the head, the chain, the tail.
  std::string blockId;
  bool enabled = false;
  {
    juce::ScopedLock lock(chainMutex);
    if (auto* block = blockAtPosition(position, rightLane)) {
      blockId = block->id;
      enabled = block->enabled;
    }
  }
  if (blockId.empty())
    return false;  // path shorter than the mapped slot
  return setBlockParam(blockId, "enabled", enabled ? 0.0 : 1.0);
}

// ####################
// PER-BLOCK EQ
// ####################
bool TONE3000Processor::setBlockEqBand(const std::string& blockId, int bandIndex,
                                       const juce::var& bandVar) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (!bandVar.isObject() || bandIndex < 0 || bandIndex >= BlockEq::kNumBands)
    return false;

  // A whole dot/slider drag coalesces into one undo step.
  pushChainHistory("eq:" + juce::String(blockId) + ":" + juce::String(bandIndex));

  if (!block->eq.setBandFromVar(bandIndex, bandVar))
    return false;

  // Band edits arrive at drag rate; converge pollers after the gesture ends.
  deferredRevisionBump();
  return true;
}

bool TONE3000Processor::setBlockEqEnabled(const std::string& blockId, bool enabled) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (block->eq.isEnabled() == enabled)
    return true;

  pushChainHistory();
  block->eq.setEnabled(enabled);
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockEqPre(const std::string& blockId, bool pre) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (block->eq.isPre() == pre)
    return true;

  pushChainHistory();
  block->eq.setPre(pre);
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::resetBlockEq(const std::string& blockId) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  pushChainHistory();
  block->eq.resetToDefault();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockSpectrumEnabled(const std::string& blockId, bool enabled) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  block->spectrum.setEnabled(enabled);
  return true;
}

juce::var TONE3000Processor::getBlockSpectrum(const std::string& blockId) {
  // getSpectrum does the FFT on this (message) thread over a lock-free ring,
  // so the chain lock is only held for the block lookup + analysis.
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return {};

  return block->spectrum.getSpectrum();
}

void TONE3000Processor::disableAllBlockSpectrums() {
  juce::ScopedLock lock(chainMutex);
  for (auto& chain : lanes)
    for (auto& block : chain)
      block->spectrum.setEnabled(false);
}

void TONE3000Processor::setAccessToken(const juce::String& token, const juce::String& apiOrigin) {
  juce::ScopedLock lock(accessTokenMutex);
  accessToken = token;
  accessTokenOrigin = apiOrigin;
  DBG("TONE3000 access token updated (" << token.length() << " chars)");
}

juce::String TONE3000Processor::getAccessToken() const {
  juce::ScopedLock lock(accessTokenMutex);
  return accessToken;
}
