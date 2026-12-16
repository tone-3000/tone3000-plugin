#include "MockBackend.h"

#include <cmath>

namespace t3k::ui::testbed {

namespace {

juce::var obj(std::initializer_list<std::pair<const char*, juce::var>> props) {
  auto* o = new juce::DynamicObject();
  for (const auto& [k, v] : props)
    o->setProperty(k, v);
  return juce::var(o);
}

juce::var defaultChain() {
  return obj({{"revision", 1},
              {"canUndo", false},
              {"canRedo", false},
              {"stereoEnabled", false},
              {"activeSide", "left"},
              {"stereoInput", false},
              {"standalone", false},
              {"inputMode", "stereo"},
              {"namFullSize", false},
              {"multiCore", true},
              {"sampleRate", 48000},
              {"chain", juce::Array<juce::var>()}});
}

// The slider parameters and their values where the scenario sets none, all
// normalized 0..1.
struct SliderDefault {
  const char* id;
  float value;
};
constexpr SliderDefault kSliders[] = {
    {"inputLevel", 0.5f},        {"outputLevel", 0.5f},   {"outputBalance", 0.5f},
    {"spreadOffset", 0.62f},     {"spreadWobble", 0.25f}, {"spreadCrossover", 0.5f},
    {"alignOffset", 0.5f},       {"alignWobble", 0.25f},  {"alignCrossover", 0.5f},
    {"chainPanLeft", 0.0f},      {"chainPanRight", 1.0f},
    {"toneBass", 0.5f},          {"toneMid", 0.55f},      {"toneTreble", 0.45f},
    {"gateThreshold", 0.35f},    {"inputCalibrationLevel", 0.5f},
    // The gate deck's real-unit defaults (50 ms / 20 ms / 80 dB) on their
    // normalised maps (KnobScale.h).
    {"gateRelease", 0.5f},       {"gateHold", 0.1f},      {"gateRange", 1.0f},
    // Pitch shift at 0 st (centre) with its deck at the defaults: tonality
    // Off (top), the 30 ms buffer (second of four detents), Mix fully shifted.
    {"pitchSemitones", 0.5f},    {"pitchTonality", 1.0f},  {"pitchWindow", 1.0f / 3.0f},
    {"pitchMix", 1.0f},
};
struct ToggleDefault {
  const char* id;
  bool value;
};
constexpr ToggleDefault kToggles[] = {
    {"spreadEnabled", false},          {"spreadWobbleEnabled", true},
    {"spreadCrossoverEnabled", true},  {"spreadDiffuseEnabled", true},
    {"alignEnabled", false},           {"alignWobbleEnabled", false},
    {"alignCrossoverEnabled", false},  {"alignDiffuseEnabled", false},
    {"chainPanLinked", true},
    {"chainSoloLeft", false},          {"chainSoloRight", false},
    {"chainInvertLeft", false},        {"chainInvertRight", false},
    {"gateEnabled", true},             {"toneEqEnabled", true},
    {"pitchEnabled", false},           {"pitchStep", true},
    {"calibrateInput", false},         {"osEnabled", false},
};

}  // namespace

struct MockBackend::Params : juce::AudioProcessor {
  explicit Params(const juce::var& scenario) {
    const auto& sliders = scenario["sliders"];
    for (const auto& s : kSliders) {
      auto* p = new juce::AudioParameterFloat(juce::ParameterID{s.id, 1}, s.id,
                                              juce::NormalisableRange<float>(0.0f, 1.0f), s.value);
      if (sliders.hasProperty(s.id))
        *p = static_cast<float>(static_cast<double>(sliders[s.id]));
      addParameter(p);
    }
    const auto& toggles = scenario["toggles"];
    for (const auto& t : kToggles) {
      auto* p = new juce::AudioParameterBool(juce::ParameterID{t.id, 1}, t.id, t.value);
      if (toggles.hasProperty(t.id))
        *p = static_cast<bool>(toggles[t.id]);
      addParameter(p);
    }
    auto* os = new juce::AudioParameterChoice(juce::ParameterID{"osFactor", 1}, "osFactor",
                                              juce::StringArray{"2x", "4x", "8x"}, 0);
    if (scenario["comboBoxes"].hasProperty("osFactor"))
      *os = static_cast<int>(scenario["comboBoxes"]["osFactor"]);
    addParameter(os);
  }

  juce::RangedAudioParameter* find(const juce::String& id) {
    for (auto* p : getParameters())
      if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(p))
        if (ranged->getParameterID() == id)
          return ranged;
    return nullptr;
  }

  // Inert AudioProcessor boilerplate.
  const juce::String getName() const override { return "MockParams"; }
  void prepareToPlay(double, int) override {}
  void releaseResources() override {}
  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
  double getTailLengthSeconds() const override { return 0; }
  bool acceptsMidi() const override { return false; }
  bool producesMidi() const override { return false; }
  juce::AudioProcessorEditor* createEditor() override { return nullptr; }
  bool hasEditor() const override { return false; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}
  void getStateInformation(juce::MemoryBlock&) override {}
  void setStateInformation(const void*, int) override {}
};

MockBackend::MockBackend(const juce::var& scenario)
    : params_(std::make_unique<Params>(scenario)),
      chain_(scenario["chain"].isObject() ? scenario["chain"].clone() : defaultChain()),
      device_(scenario["device"]),
      midiMap_(scenario["midiMap"].isObject()
                   ? scenario["midiMap"]
                   : obj({{"channel", 0}, {"learnTargetId", ""}, {"mappings", juce::Array<juce::var>()}})),
      presets_(scenario["presets"].isArray() ? scenario["presets"] : juce::var(juce::Array<juce::var>())),
      meters_(scenario["meters"]),
      tuner_(scenario["tuner"].isObject() ? scenario["tuner"]
                                          : obj({{"frequency", 0}, {"confidence", 0}, {"level", -60}})),
      autoMeasure_(obj({{"state", "listening"}})),
      version_(scenario["version"].isVoid() ? "1.4.2" : scenario["version"].toString()) {
  if (!chain_["revision"].isInt() && !chain_["revision"].isDouble())
    chain_.getDynamicObject()->setProperty("revision", 1);
}

MockBackend::~MockBackend() = default;

juce::RangedAudioParameter* MockBackend::parameter(const juce::String& id) {
  return params_->find(id);
}

juce::var MockBackend::okResult() { return obj({{"ok", true}, {"error", ""}}); }

void MockBackend::bumpChain() {
  auto* o = chain_.getDynamicObject();
  o->setProperty("revision", static_cast<int>(o->getProperty("revision")) + 1);
}

namespace {
// The lanes of a chain payload.
constexpr const char* kLaneKeys[] = {"chainHead", "chain", "chainRight", "chainTail"};
}  // namespace

void MockBackend::notifyMidiMapChanged() {
  listeners.call([](Listener& l) { l.midiMapChanged(); });
}

void MockBackend::setChain(juce::var chain) {
  chain_ = std::move(chain);
  bumpChain();
}

void MockBackend::setDevice(juce::var device) {
  device_ = std::move(device);
  listeners.call([](Listener& l) { l.audioDeviceChanged(); });
}

juce::var MockBackend::getChainState(int knownRevision) {
  if (knownRevision == static_cast<int>(chain_["revision"]))
    return obj({{"revision", chain_["revision"]}, {"unchanged", true}});
  return chain_;
}

juce::uint32 MockBackend::chainRevision() {
  return static_cast<juce::uint32>(static_cast<int>(chain_["revision"]));
}

juce::var MockBackend::loadLocalTonePath(const juce::File&, const std::string&) {
  return obj({{"blockId", "blk-local"}});
}

juce::var MockBackend::loadLocalToneUrls(const juce::Array<juce::URL>&, const std::string&) {
  return obj({{"blockId", "blk-local"}});
}

void MockBackend::setSpreadPre(bool pre) {
  chain_.getDynamicObject()->setProperty("spreadPre", pre);
  bumpChain();
}

void MockBackend::setInputMode(const juce::String& mode) {
  auto* chain = chain_.getDynamicObject();
  chain->setProperty("inputMode", mode);
  // Mirrors the processor's dualMonoEngaged(): the mode runs only on a mono
  // chain with a stereo source and a stereo rig (stereoOutput defaults on).
  chain->setProperty("dualMonoActive",
                     mode == "dual" && !static_cast<bool>(chain_["stereoEnabled"]) &&
                         static_cast<bool>(chain_["stereoInput"]) &&
                         static_cast<bool>(chain_.getProperty("stereoOutput", true)));
  bumpChain();
}

void MockBackend::setNamSlimSizeDefault(double slimSize) {
  chain_.getDynamicObject()->setProperty("namSlimSizeDefault", slimSize);
  bumpChain();
}

// Written through like the processor does it, so the store's synchronous
// refresh after the call replays into the open block card.
bool MockBackend::setBlockSlimSize(const std::string& blockId, double slimSize) {
  for (const auto* lane : kLaneKeys) {
    if (auto* blocks = chain_[lane].getArray()) {
      for (auto& block : *blocks) {
        auto* params = block["params"].getDynamicObject();
        if (block["blockId"].toString().toStdString() != blockId || params == nullptr) continue;
        params->setProperty("slimSize", slimSize);
        bumpChain();
        return true;
      }
    }
  }
  return false;
}

// The processor's rule for a block that has the choice: the image follows
// the setting, and the chain puts out stereo while any block runs stereo.
bool MockBackend::setBlockIrStereo(const std::string& blockId, bool stereo) {
  bool found = false, anyStereo = false;
  for (const char* lane : kLaneKeys) {
    auto* blocks = chain_[lane].getArray();
    if (blocks == nullptr) continue;
    for (auto& block : *blocks) {
      if (block["blockId"].toString().toStdString() == blockId) {
        block.getDynamicObject()->setProperty("irImage", stereo ? "stereo" : "mono-user");
        found = true;
      }
      anyStereo = anyStereo || block["irImage"].toString() == "stereo";
    }
  }
  if (!found) return false;
  chain_.getDynamicObject()->setProperty("stereoIrActive", anyStereo);
  bumpChain();
  return true;
}

namespace {
const char* laneKey(const juce::String& side) {
  return side == "head" ? "chainHead" : side == "tail" ? "chainTail" : side == "right" ? "chainRight" : "chain";
}
bool isInsert(const juce::var& item) {
  const auto kind = item["kind"].toString();
  return kind != "tone" && kind != "effect";
}
juce::var makeInsert() {
  static int serial = 0;
  return obj({{"blockId", "ins-mock-" + juce::String(++serial)}, {"kind", "insert"}});
}

struct Slot {
  juce::Array<juce::var>* lane = nullptr;
  int index = -1;

  juce::var item() const { return lane != nullptr ? (*lane)[index] : juce::var(); }
};

Slot findSlot(const juce::var& chain, const std::string& blockId) {
  if (blockId.empty()) return {};
  const juce::String id(blockId);
  for (const char* key : kLaneKeys)
    if (auto* lane = chain[key].getArray())
      for (int i = 0; i < lane->size(); ++i)
        if ((*lane)[i]["blockId"].toString() == id) return {lane, i};
  return {};
}

// TONE3000Processor::normalizeLaneInserts: the lane's baseline of empty
// slots, counted against the columns already filled ahead of it.
void normalizeInserts(juce::Array<juce::var>& lane, int slotsBefore = 0) {
  int inserts = 0;
  for (const auto& item : lane) inserts += isInsert(item) ? 1 : 0;
  const int required = std::max(5 - slotsBefore - (lane.size() - inserts), 1);
  for (int i = lane.size() - 1; i >= 0 && inserts > required; --i)
    if (isInsert(lane[i])) {
      lane.remove(i);
      --inserts;
    }
  for (; inserts < required; ++inserts) lane.add(makeInsert());
}

// TONE3000Processor::alignLaneLengths. A shared lane without its routing
// goes back to its home chain (the head to its front, the tail to its end).
// The last lane of the rig carries the baseline of free slots (the tail on a
// merged rig, the chains otherwise); the lanes ahead of it hold what the
// user put in them, one slot at least. The merge bus is mono behind a
// loaded, enabled amp in the tail and on a mono rig.
void shapeLanes(juce::var& chain) {
  auto* state = chain.getDynamicObject();
  if (state == nullptr) return;
  const auto laneOf = [&](const char* key) -> juce::Array<juce::var>* {
    if (!chain[key].isArray()) state->setProperty(key, juce::Array<juce::var>());
    return chain[key].getArray();
  };
  const bool branched = chain["branch"].isObject(), merged = chain["merge"].isObject();
  auto* head = laneOf("chainHead");
  auto* tail = laneOf("chainTail");
  auto* left = laneOf("chain");
  // A mono rig has no right chain: the left one stands in for it below.
  auto* right = chain["chainRight"].isArray() ? chain["chainRight"].getArray() : left;
  if (!branched && !head->isEmpty()) {
    auto* home = laneOf(laneKey(chain.getProperty("branchSide", "left").toString()));
    for (int i = head->size(); --i >= 0;) home->insert(0, (*head)[i]);
    head->clear();
  }
  if (!merged && !tail->isEmpty()) {
    laneOf(laneKey(chain.getProperty("mergeSide", "left").toString()))->addArray(*tail);
    tail->clear();
  }
  const auto keepOneSlot = [](juce::Array<juce::var>& lane) {
    if (lane.isEmpty()) lane.add(makeInsert());
  };
  if (branched) keepOneSlot(*head);
  const int headColumns = head->size();
  if (merged) {
    keepOneSlot(*left);
    keepOneSlot(*right);
    normalizeInserts(*tail, headColumns + std::max(left->size(), right->size()));
    bool mono = !static_cast<bool>(chain.getProperty("stereoOutput", true));
    for (const auto& item : *tail)
      mono = mono || (item["tone"]["format"].toString() == "nam" && item["loaded"] &&
                      static_cast<bool>(item["params"].getProperty("enabled", true)));
    chain["merge"].getDynamicObject()->setProperty("mono", mono);
  } else {
    normalizeInserts(*left, headColumns);
    if (right != left) normalizeInserts(*right, headColumns);
  }
  if (!branched) state->removeProperty("chainHead");
  if (!merged) state->removeProperty("chainTail");
}
}  // namespace

void MockBackend::setActiveEditChain(const juce::String& side) {
  chain_.getDynamicObject()->setProperty("activeSide", chain_[laneKey(side)].isArray() ? side : "left");
  bumpChain();
}

// Adding, duplicating and pasting all fill a vacant tile or insert before an
// occupied one. Each new block owns its settings and gets a fresh id.
std::string MockBackend::placeBlock(juce::var block, juce::Array<juce::var>* lane, int index) {
  if (lane == nullptr || !block.isObject() || isInsert(block)) return {};
  const auto id = juce::Uuid().toString();
  block.getDynamicObject()->setProperty("blockId", id);
  index = juce::jlimit(0, lane->size(), index);
  if (index < lane->size() && isInsert((*lane)[index]))
    lane->set(index, block);
  else
    lane->insert(index, block);
  shapeLanes(chain_);
  bumpChain();
  return id.toStdString();
}

std::string MockBackend::addEffect(ChainEffect effect, const std::string& targetInsertId) {
  if (effect == ChainEffect::none) return {};
  auto target = findSlot(chain_, targetInsertId);
  if (target.lane == nullptr || !isInsert(target.item())) {
    if (!targetInsertId.empty()) return {};
    target.lane = chain_[laneKey(chain_["activeSide"].toString())].getArray();
    if (target.lane == nullptr) target.lane = chain_["chain"].getArray();
    if (target.lane == nullptr) return {};
    target.index = 0;
    while (target.index < target.lane->size() && !isInsert(target.item())) ++target.index;
  }
  const auto fx = defaultEffectParams(effect);
  const auto params = obj({{"enabled", true}, {"normalize", false}, {"mix", defaultEffectMix(effect)},
                           {"fxTime", fx.fxTime}, {"fxRate", fx.fxRate}, {"fxDepth", fx.fxDepth},
                           {"fxFeedback", fx.fxFeedback}});
  return placeBlock(obj({{"kind", "effect"}, {"effect", effectToString(effect)}, {"params", params}}),
                    target.lane, target.index);
}

bool MockBackend::setBlockParam(const std::string& blockId, const juce::String& param, double value) {
  const auto block = findSlot(chain_, blockId).item();
  if (!block.isObject() || isInsert(block) || !std::isfinite(value)) return false;
  auto* params = block["params"].getDynamicObject();
  if (params == nullptr) return false;
  if (param == "enabled" || param == "normalize")
    params->setProperty(param, value > 0.5);
  else if (param == "mix" || param == "inputGain" || param == "outputGain")
    params->setProperty(param, juce::jlimit(0.0, 1.0, value));
  else {
    EffectParams fx;
    if (!setEffectParam(fx, effectFromString(block["effect"].toString()), param, value)) return false;
    if (param == "fxTime") params->setProperty(param, fx.fxTime);
    if (param == "fxRate") params->setProperty(param, fx.fxRate);
    if (param == "fxDepth") params->setProperty(param, fx.fxDepth);
    if (param == "fxFeedback") params->setProperty(param, fx.fxFeedback);
  }
  bumpChain();
  return true;
}

std::string MockBackend::duplicateChainBlock(const std::string& blockId, const juce::String& side, int index) {
  return placeBlock(findSlot(chain_, blockId).item().clone(), chain_[laneKey(side)].getArray(), index);
}

bool MockBackend::copyChainBlock(const std::string& blockId) {
  const auto block = findSlot(chain_, blockId).item();
  if (!block.isObject() || isInsert(block)) return false;
  clipboard_ = block.clone();
  chain_.getDynamicObject()->setProperty("canPasteBlock", true);
  bumpChain();
  return true;
}

std::string MockBackend::pasteChainBlock(const juce::String& side, int index) {
  return placeBlock(clipboard_.clone(), chain_[laneKey(side)].getArray(), index);
}

bool MockBackend::removeChainBlock(const std::string& blockId) {
  const auto slot = findSlot(chain_, blockId);
  if (slot.lane == nullptr || isInsert(slot.item())) return false;
  slot.lane->remove(slot.index);
  shapeLanes(chain_);
  bumpChain();
  return true;
}

bool MockBackend::reorderChainBlocks(const std::vector<std::string>& newOrder) {
  if (newOrder.empty()) return false;
  auto* lane = findSlot(chain_, newOrder.front()).lane;
  if (lane == nullptr || newOrder.size() != static_cast<size_t>(lane->size())) return false;
  juce::Array<juce::var> ordered;
  for (const auto& id : newOrder) {
    const auto slot = findSlot(chain_, id);
    if (slot.lane != lane || ordered.contains(slot.item())) return false;
    ordered.add(slot.item());
  }
  lane->swapWith(ordered);
  shapeLanes(chain_);
  bumpChain();
  return true;
}

// TONE3000Processor::moveBlockToChain: from whichever lane holds the block
// into a live one; an empty slot crosses lanes only on a routed rig.
bool MockBackend::moveBlockToChain(const std::string& blockId, const juce::String& side, int index) {
  chainMoves_.push_back({blockId, side, index});
  const bool routed = chain_["branch"].isObject() || chain_["merge"].isObject();
  auto* to = chain_[laneKey(side)].getArray();
  const auto from = findSlot(chain_, blockId);
  if (to == nullptr || from.lane == nullptr || from.lane == to) return false;
  const auto block = from.item();
  if (isInsert(block) && !routed) return false;
  from.lane->remove(from.index);
  to->insert(juce::jlimit(0, to->size(), index), block);
  shapeLanes(chain_);
  bumpChain();
  return true;
}

void MockBackend::setMultiCore(bool enabled) {
  chain_.getDynamicObject()->setProperty("multiCore", enabled);
  bumpChain();
}

juce::var MockBackend::getBlockSpectrum(const std::string& blockId) {
  if (signal_ != nullptr) return signal_->spectrum(blockId);
  // A static guitar-ish spectrum: low-mid hump falling off.
  juce::Array<juce::var> bins;
  for (int i = 0; i < 64; ++i) {
    const double x = i / 63.0;
    const double hump = -18 - 55 * std::pow(x - 0.28, 2) * 4;
    const double wiggle = 4 * std::sin(i * 1.7) * std::exp(-x * 1.5);
    bins.add(juce::jlimit(-100.0, -8.0, hump + wiggle));
  }
  return bins;
}

juce::var MockBackend::getPresetList() { return obj({{"presets", presets_}}); }

juce::var MockBackend::savePreset(const juce::String& name) {
  const juce::String id = "user-" + juce::String(juce::Time::currentTimeMillis());
  auto preset = obj({{"id", id}, {"name", name}, {"factory", false}});
  presets_.append(preset);
  chain_.getDynamicObject()->setProperty("preset", obj({{"id", id}, {"name", name}}));
  bumpChain();
  return obj({{"id", id}, {"name", name}});
}

bool MockBackend::loadPreset(const juce::String& presetId) {
  for (const auto& p : *presets_.getArray()) {
    if (p["id"].toString() == presetId) {
      chain_.getDynamicObject()->setProperty("preset", obj({{"id", p["id"]}, {"name", p["name"]}}));
      bumpChain();
      break;
    }
  }
  return true;
}

bool MockBackend::movePreset(const juce::String& presetId, int delta) {
  presetMoves_.push_back({presetId, delta});
  auto* all = presets_.getArray();
  if (all == nullptr || delta == 0) return false;
  // Same rule as PresetManager::move: shift by `delta` within the preset's
  // own section, clamped to that section's ends, then rewrite the whole
  // list user-first / factory-second the way list() returns it.
  int index = -1;
  for (int i = 0; i < all->size(); ++i)
    if ((*all)[i]["id"].toString() == presetId) index = i;
  if (index < 0) return false;
  const bool factory = (*all)[index]["factory"];
  juce::Array<juce::var> section, others;
  for (const auto& p : *all) (static_cast<bool>(p["factory"]) == factory ? section : others).add(p);
  int from = -1;
  for (int i = 0; i < section.size(); ++i)
    if (section[i]["id"].toString() == presetId) from = i;
  const int to = juce::jlimit(0, section.size() - 1, from + delta);
  if (to == from) return false;
  section.move(from, to);
  juce::Array<juce::var> ordered;
  ordered.addArray(factory ? others : section);
  ordered.addArray(factory ? section : others);
  presets_ = ordered;
  return true;
}

juce::var MockBackend::getAudioInputLevels() {
  if (signal_ != nullptr) {
    const auto* channels = device_["inputChannels"].getArray();
    return signal_->inputLevels(channels != nullptr ? channels->size() : 0);
  }
  juce::Array<juce::var> levels;
  if (const auto* channels = device_["inputChannels"].getArray())
    for (int i = 0; i < channels->size(); ++i)
      levels.add(-24);
  return levels;
}

void MockBackend::setMidiChannelFilter(int channel) {
  midiMap_.getDynamicObject()->setProperty("channel", channel);
  notifyMidiMapChanged();
}

void MockBackend::startMidiLearn(const juce::String& targetId) {
  midiMap_.getDynamicObject()->setProperty("learnTargetId", targetId);
  notifyMidiMapChanged();
}

void MockBackend::cancelMidiLearn() {
  midiMap_.getDynamicObject()->setProperty("learnTargetId", "");
  notifyMidiMapChanged();
}

bool MockBackend::removeMidiMapping(const juce::String& targetId) {
  juce::Array<juce::var> kept;
  for (const auto& m : *midiMap_["mappings"].getArray())
    if (m["targetId"].toString() != targetId)
      kept.add(m);
  midiMap_.getDynamicObject()->setProperty("mappings", kept);
  notifyMidiMapChanged();
  return true;
}

// As MidiMapper::setCcMapping: replace any mapping for the target, and a
// typed number supersedes a learn armed for the same target.
bool MockBackend::setMidiCcMapping(const juce::String& targetId, int cc) {
  if (cc < 0 || cc > 127) return false;
  juce::Array<juce::var> kept;
  for (const auto& m : *midiMap_["mappings"].getArray())
    if (m["targetId"].toString() != targetId)
      kept.add(m);
  auto* mapping = new juce::DynamicObject();
  mapping->setProperty("targetId", targetId);
  mapping->setProperty("source", "cc");
  mapping->setProperty("number", cc);
  kept.add(juce::var(mapping));
  auto* map = midiMap_.getDynamicObject();
  map->setProperty("mappings", kept);
  if (map->getProperty("learnTargetId").toString() == targetId) map->setProperty("learnTargetId", "");
  notifyMidiMapChanged();
  return true;
}

juce::var MockBackend::getMeterLevels() {
  if (signal_ != nullptr)
    return signal_->meters(chain_);
  if (meters_.isObject())
    return meters_;
  auto* blocks = new juce::DynamicObject();
  for (const char* lane : kLaneKeys)
    if (const auto* items = chain_[lane].getArray())
      for (const auto& item : *items)
        if (!isInsert(item))
          blocks->setProperty(item["blockId"].toString(), obj({{"in", -22}, {"out", -16}}));
  return obj({{"input", juce::Array<juce::var>{-18, -21}},
              {"output", juce::Array<juce::var>{-12, -14}},
              {"blocks", juce::var(blocks)},
              {"cpu", 0.11},
              {"correlation", 0.85}});
}

// TONE3000Processor's routing gestures. "Branch here" on a chain makes its
// blocks up to the slot the shared head; "merge here" makes the ones after
// it the shared tail. One of each at most, and neither moves: a second
// request is refused until the first is cleared, which returns the shared
// blocks to the chain they came from.
bool MockBackend::setChainBranch(const juce::String& side, const std::string& after) {
  return setRouting("branch", side, after);
}
bool MockBackend::clearChainBranch() { return clearRouting("branch"); }
bool MockBackend::setChainMerge(const juce::String& side, const std::string& after) {
  return setRouting("merge", side, after);
}
bool MockBackend::clearChainMerge() { return clearRouting("merge"); }

bool MockBackend::setRouting(const juce::String& routing, const juce::String& side, const std::string& after) {
  auto* state = chain_.getDynamicObject();
  if (state == nullptr || !chain_.getProperty("stereoEnabled", false) || (side != "left" && side != "right")) return false;
  auto* lane = chain_[laneKey(side)].getArray();
  const auto slot = findSlot(chain_, after);
  if (lane == nullptr || slot.lane != lane || chain_[juce::Identifier(routing)].isObject()) return false;
  const int index = slot.index;

  const bool branch = routing == "branch";
  const int from = branch ? 0 : index + 1, to = branch ? index + 1 : lane->size();
  juce::Array<juce::var> shared;
  for (int i = from; i < to; ++i) shared.add((*lane)[i]);
  lane->removeRange(from, to - from);
  state->setProperty(branch ? "chainHead" : "chainTail", shared);
  state->setProperty(juce::Identifier(routing + "Side"), side);
  state->setProperty(juce::Identifier(routing), branch ? obj({}) : obj({{"mono", false}}));
  // A branched rig has a mono source: one channel feeds the head.
  if (const auto mode = chain_["inputMode"].toString(); branch && (mode == "stereo" || mode == "dual"))
    state->setProperty("inputMode", "left");
  if (!branch)  // a merged chain ends on its last block
    for (const char* key : {"chain", "chainRight"})
      if (auto* chain = chain_[key].getArray())
        while (chain->size() > 1 && isInsert(chain->getLast())) chain->removeLast();
  shapeLanes(chain_);
  bumpChain();
  return true;
}

bool MockBackend::clearRouting(const juce::String& routing) {
  auto* state = chain_.getDynamicObject();
  if (state == nullptr || !chain_.getProperty("stereoEnabled", false) || !chain_[juce::Identifier(routing)].isObject())
    return false;
  state->removeProperty(juce::Identifier(routing));
  if (chain_["activeSide"].toString() == (routing == "branch" ? "head" : "tail"))
    state->setProperty("activeSide", chain_.getProperty(juce::Identifier(routing + "Side"), "left"));
  shapeLanes(chain_);
  bumpChain();
  return true;
}

}  // namespace t3k::ui::testbed
