#include "Processor.h"

#include <cmath>
#include <set>

namespace t3k::scenes {

// Bound imported data independently of the size of the enclosing preset.
constexpr size_t kMaxSceneSlotsPerLane = 128;
constexpr int kMaxSceneName = 32;
constexpr int kSceneBankVersion = 1;

bool validName(const juce::String& name) {
  return name.isNotEmpty() && name.length() <= kMaxSceneName && !name.containsAnyOf("\r\n\t");
}

bool inRange(const juce::var& value, double low, double high) {
  return (value.isDouble() || value.isInt()) && static_cast<double>(value) >= low &&
         static_cast<double>(value) <= high;
}

// A scene references tone blocks by stable id. An empty id describes an
// insert slot. No model id, tone JSON, engine or sample data lives here.
struct SceneBlock {
  std::string id;
  ChainBlockType type = ChainBlockType::INSERT;
  bool enabled = false, normalize = false, irStereo = false;
  float input = 0, output = 0, mix = 0;
  BlockEq eq;

  juce::ValueTree save() const {
    if (id.empty())
      return juce::ValueTree("Insert");
    juce::ValueTree tree("Block");
    tree.setProperty("id", juce::String(id), nullptr);
    tree.setProperty("type", chainBlockTypeToString(type), nullptr);
    tree.setProperty("enabled", enabled, nullptr);
    tree.setProperty("normalize", normalize, nullptr);
    tree.setProperty("irStereo", irStereo, nullptr);
    tree.setProperty("inputGain", input, nullptr);
    tree.setProperty("outputGain", output, nullptr);
    tree.setProperty("mix", mix, nullptr);
    tree.appendChild(eq.toValueTree(), nullptr);
    return tree;
  }

  bool read(const juce::ValueTree& tree) {
    if (tree.hasType("Insert"))
      return true;
    if (!tree.hasType("Block") || !tree["id"].isString() || tree["id"].toString().isEmpty() ||
        tree["id"].toString().getNumBytesAsUTF8() > 128 || !tree["type"].isString() ||
        (tree["type"] != "nam" && tree["type"] != "ir") ||
        !tree["enabled"].isBool() || !tree["normalize"].isBool() || !tree["irStereo"].isBool() ||
        !inRange(tree["inputGain"], 0, 1) || !inRange(tree["outputGain"], 0, 1) ||
        !inRange(tree["mix"], 0, 1))
      return false;
    id = tree["id"].toString().toStdString();
    type = chainBlockTypeFromString(tree["type"].toString());
    enabled = tree["enabled"];
    normalize = tree["normalize"];
    irStereo = tree["irStereo"];
    input = static_cast<float>(tree["inputGain"]);
    output = static_cast<float>(tree["outputGain"]);
    mix = static_cast<float>(tree["mix"]);
    const auto settings = tree.getChildWithName("Eq");
    if (settings.getNumChildren() != BlockEq::kNumBands ||
        (settings.hasProperty("enabled") && !settings["enabled"].isBool()) ||
        (settings.hasProperty("pre") && !settings["pre"].isBool()))
      return false;
    int index = 0;
    for (const auto& band : settings) {
      if (!band.hasType("Band") || !band["type"].isString() ||
          !inRange(band["freqHz"], BlockEq::kMinFreqHz, BlockEq::kMaxFreqHz) ||
          !inRange(band["gainDb"], -BlockEq::kMaxAbsGainDb, BlockEq::kMaxAbsGainDb) ||
          !inRange(band["q"], BlockEq::kMinQ, BlockEq::kMaxQ))
        return false;
      const auto role = band["type"].toString();
      const auto parsed = BlockEq::bandTypeFromString(role);
      if (BlockEq::bandTypeToString(BlockEq::coerceTypeForBand(index++, parsed)) != role)
        return false;
    }
    // Let BlockEq supply defaults for newer fields. Unknown properties
    // cannot leak back out because save() projects the typed settings.
    eq.restoreFromValueTree(settings);
    return true;
  }
};

}  // namespace t3k::scenes

using t3k::scenes::inRange;
using t3k::scenes::kMaxSceneSlotsPerLane;
using t3k::scenes::SceneBlock;
using t3k::scenes::validName;

struct PresetScene {
  juce::String name;
  juce::ValueTree params;
  bool stereo = false, spreadPre = false;
  std::optional<ChainSide> branch, merge;
  std::array<std::vector<SceneBlock>, kNumLanes> lanes;

  // Mirror the downstream NAM rule in processLane for a destination
  // that hasn't been installed yet. In a stereo rig only the merge bus
  // can run a two-channel IR. In mono, Right is dormant.
  bool allowsStereoIr(ChainSide side, size_t position) const {
    if (stereo && side != ChainSide::Tail)
      return false;
    const auto hasAmp = [&](ChainSide s, size_t first = 0) {
      const auto& blocks = lanes[static_cast<size_t>(laneIndex(s))];
      for (size_t j = first; j < blocks.size(); ++j)
        if (blocks[j].type == ChainBlockType::NAM && blocks[j].enabled)
          return true;
      return false;
    };
    return !hasAmp(side, position + 1) &&
           (side != ChainSide::Head || !hasAmp(ChainSide::Left)) &&
           (side == ChainSide::Tail || !hasAmp(ChainSide::Tail));
  }

  juce::ValueTree save(int index) const {
    juce::ValueTree tree("Scene");
    tree.setProperty("index", index, nullptr);
    tree.setProperty("name", name, nullptr);
    tree.setProperty("stereoEnabled", stereo, nullptr);
    tree.setProperty("spreadPre", spreadPre, nullptr);
    if (branch)
      tree.setProperty("branchSide", chainSideName(*branch), nullptr);
    if (merge)
      tree.setProperty("mergeSide", chainSideName(*merge), nullptr);
    tree.appendChild(params.createCopy(), nullptr);
    for (const auto side : kChainSides) {
      juce::ValueTree lane(chainSideTreeName(side));
      for (const auto& block : lanes[static_cast<size_t>(laneIndex(side))])
        lane.appendChild(block.save(), nullptr);
      tree.appendChild(lane, nullptr);
    }
    return tree;
  }

  bool read(const juce::ValueTree& tree, const juce::AudioProcessorValueTreeState& parameters,
            const std::vector<juce::String>& ids) {
    if (!tree["name"].isString())
      return false;
    name = tree["name"].toString().trim();
    if (!validName(name) || !tree["stereoEnabled"].isBool() ||
        !tree["spreadPre"].isBool() || tree.getNumChildren() != 1 + kNumLanes)
      return false;
    stereo = tree["stereoEnabled"];
    spreadPre = tree["spreadPre"];
    const auto readHome = [&](const char* key, std::optional<ChainSide>& home) {
      if (!tree.hasProperty(key))
        return true;
      home = chainSideFromName(tree[key].toString());
      return home == ChainSide::Left || home == ChainSide::Right;
    };
    if (!readHome("branchSide", branch) || !readHome("mergeSide", merge))
      return false;

    // User presets and scenes follow the same evolution rule. Accept
    // additional ids, default missing controls and validate every value
    // this build can apply before it can change a live rig.
    const auto saved = tree.getChildWithName("Params");
    if (saved.getNumChildren() == 0 || saved.getNumChildren() > 256)
      return false;
    std::set<juce::String> keys;
    for (const auto& item : saved) {
      const auto id = item["id"].toString();
      if (!item.hasType("Param") || !item["id"].isString() || id.isEmpty() ||
          id.length() > 128 || !keys.insert(id).second)
        return false;
    }
    params = juce::ValueTree("Params");
    bool recognized = false;
    for (const auto& id : ids) {
      const auto item = saved.getChildWithProperty("id", id);
      const auto* param = parameters.getParameter(id);
      if (param == nullptr)
        continue;
      recognized |= item.isValid();
      const auto setting = item.getProperty("value", static_cast<double>(
          param->convertFrom0to1(param->getDefaultValue())));
      const auto& range = param->getNormalisableRange();
      if ((item.isValid() && !item.hasProperty("value")) ||
          !inRange(setting, range.start, range.end) ||
          (param->isDiscrete() && std::trunc(static_cast<double>(setting)) != static_cast<double>(setting)))
        return false;
      juce::ValueTree value("Param");
      value.setProperty("id", id, nullptr);
      value.setProperty("value", static_cast<double>(setting), nullptr);
      params.appendChild(value, nullptr);
    }

    if (!recognized)
      return false;
    std::set<std::string> seen;
    for (const auto side : kChainSides) {
      const auto lane = tree.getChildWithName(chainSideTreeName(side));
      const bool inactive = (side == ChainSide::Head && !branch) ||
                            (side == ChainSide::Tail && !merge);
      if (!lane.isValid() || (lane.getNumChildren() == 0) != inactive ||
          lane.getNumChildren() > static_cast<int>(kMaxSceneSlotsPerLane))
        return false;
      for (const auto& item : lane) {
        auto& block = lanes[static_cast<size_t>(laneIndex(side))].emplace_back();
        if (!block.read(item) || (!block.id.empty() && !seen.insert(block.id).second))
          return false;
      }
    }
    return true;
  }
};

bool SceneBank::hasMonoPre() const {
  for (const auto& scene : slots)
    if (scene && !scene->stereo && scene->spreadPre)
      return true;
  return false;
}

juce::String TONE3000Processor::sceneName(size_t index) const {
  return scenes.slots[index] ? scenes.slots[index]->name : juce::String();
}

void TONE3000Processor::appendScenes(juce::ValueTree& snapshot) const {
  juce::ValueTree bank("Scenes");
  for (size_t i = 0; i < scenes.slots.size(); ++i)
    if (const auto& slot = scenes.slots[i])
      bank.appendChild(slot->save(static_cast<int>(i)), nullptr);
  if (bank.getNumChildren() > 0) {
    bank.setProperty("version", t3k::scenes::kSceneBankVersion, nullptr);
    bank.setProperty("active", scenes.active, nullptr);
    snapshot.appendChild(bank, nullptr);
  }
}

SceneBank TONE3000Processor::readScenes(const juce::ValueTree& snapshot) const {
  SceneBank result;
  const auto bank = snapshot.getChildWithName("Scenes");
  if (!bank.isValid())
    return result;
  const auto version = bank.getProperty("version", 1);
  if (!version.isInt() || static_cast<int>(version) != t3k::scenes::kSceneBankVersion ||
      bank.getNumChildren() > static_cast<int>(result.slots.size())) {
    juce::Logger::writeToLog("[Scenes] Ignoring unsupported or oversized scene bank");
    return result;
  }
  std::array<bool, 4> seen{};
  for (const auto& child : bank) {
    if (!child.hasType("Scene") || !child["index"].isInt()) {
      juce::Logger::writeToLog("[Scenes] Skipping malformed scene entry");
      continue;
    }
    const auto i = static_cast<size_t>(static_cast<int>(child["index"]));
    if (i >= result.slots.size()) {
      juce::Logger::writeToLog("[Scenes] Skipping scene outside the slot range");
      continue;
    }
    auto scene = std::make_shared<PresetScene>();
    if (!seen[i] && scene->read(child, parameters, presetParameterIds()))
      result.slots[i] = std::move(scene);
    else {
      result.slots[i].reset();
      juce::Logger::writeToLog("[Scenes] Skipping invalid or duplicate slot " +
                               juce::String(static_cast<int>(i + 1)));
    }
    seen[i] = true;
  }
  const auto active = static_cast<size_t>(static_cast<int>(bank["active"]));
  if (bank["active"].isInt() && active < result.slots.size() && result.slots[active])
    result.active = static_cast<int>(active);
  return result;
}

bool TONE3000Processor::storeScene(int index, const juce::String& rawName,
                                   std::optional<juce::uint32> expectedRevision) {
  const auto i = static_cast<size_t>(index);
  const auto name = rawName.trim();
  if (i >= scenes.slots.size() || !validName(name))
    return false;
  auto scene = std::make_shared<PresetScene>();
  scene->name = name;
  scene->params = capturePresetParameters();
  {
    juce::ScopedLock lock(chainMutex);
    if ((expectedRevision && *expectedRevision != chainRevision.load()) ||
        pendingPresetId.isNotEmpty() || audition)
      return false;
    scene->stereo = stereoEnabled.load();
    scene->spreadPre = isSpreadPre();
    if (chainBranch.active)
      scene->branch = chainBranch.home;
    if (chainMerge.active)
      scene->merge = chainMerge.home;
    std::set<std::string> seen;
    for (size_t n = 0; n < lanes.size(); ++n) {
      if (lanes[n].size() > kMaxSceneSlotsPerLane)
        return false;
      auto& slots = scene->lanes[n];
      slots.reserve(lanes[n].size());
      for (const auto& block : lanes[n]) {
        if (block->type == ChainBlockType::INSERT) {
          slots.emplace_back();
          continue;
        }
        if (!block->loaded || block->modelLoading || block->id.empty() || block->id.size() > 128 ||
            !seen.insert(block->id).second)
          return false;
        slots.push_back({block->id, block->type, block->enabled, block->normalizeEnabled,
                         block->irStereoEnabled, block->inputGainNormalized,
                         block->outputGainNormalized, block->mixNormalized, block->eq});
      }
    }
    pushChainHistory();
    deferredMidiScene = -1;
    scenes.slots[i] = std::move(scene);
    scenes.active = index;
    bumpChainRevision();
  }
  updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
  return true;
}

bool TONE3000Processor::clearScene(int index, std::optional<juce::uint32> expectedRevision) {
  const auto i = static_cast<size_t>(index);
  {
    juce::ScopedLock lock(chainMutex);
    if ((expectedRevision && *expectedRevision != chainRevision.load()) ||
        i >= scenes.slots.size() || !scenes.slots[i] || pendingPresetId.isNotEmpty() || audition)
      return false;
    pushChainHistory();
    deferredMidiScene = -1;
    scenes.slots[i].reset();
    if (scenes.active == index)
      scenes.active = -1;
    bumpChainRevision();
  }
  updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
  return true;
}

void TONE3000Processor::requestMidiScene(int index) {
  {
    juce::ScopedLock lock(chainMutex);
    deferredMidiScene = index;
  }
  dispatchMidiScene();
}

bool TONE3000Processor::hasQueuedMidiScene() const {
  juce::ScopedLock lock(chainMutex);
  return deferredMidiScene >= 0;
}

void TONE3000Processor::dispatchMidiScene() {
  int index;
  {
    juce::ScopedLock lock(chainMutex);
    if (deferredMidiScene < 0 || pendingPresetId.isNotEmpty() || chainEditFadePending.load())
      return;
    index = std::exchange(deferredMidiScene, -1);
  }
  recallScene(index);
}

TONE3000Processor::InputMode TONE3000Processor::sceneInputMode(const PresetScene& scene) const {
  const bool needsMono = scene.stereo && scene.branch.has_value();
  if (!needsMono && displacedInputMode && getInputMode() == InputMode::Left)
    return *displacedInputMode;
  return getInputMode();
}

bool TONE3000Processor::recallScene(int index) {
  const auto i = static_cast<size_t>(index);
  std::shared_ptr<const PresetScene> scene;
  bool moveSlots = false, rebuild = false, prepareRight = false, resetImage = false;
  int voices = 1;
  bool routeChanged = false;
  InputMode feed = InputMode::Left;
  struct Source {
    size_t lane, position;
    bool resetIr;
  };
  std::array<std::array<Source, kMaxSceneSlotsPerLane>, kNumLanes> sources{};
  std::array<size_t, kNumLanes> counts{};
  juce::uint32 revision = 0;
  {
    juce::ScopedLock lock(chainMutex);
    if (i >= scenes.slots.size() || !scenes.slots[i] || pendingPresetId.isNotEmpty() ||
        audition)
      return false;
    scene = scenes.slots[i];
    // A mono Spread placement change keeps voice 0 running. On the way
    // back to Pre, resolvePreVoices warms voice 1 before it reaches the
    // bus. Dual Mono needs real L/R immediately, so never reuse it there.
    feed = sceneInputMode(*scene);
    const bool dual = feed == InputMode::DualMono;
    const bool canParkVoice = !stereoEnabled.load() && !scene->stereo && !dual;
    voices = !scene->stereo && (dual || scene->spreadPre) ? 2 : 1;
    routeChanged = scene->stereo != stereoEnabled.load() ||
                   (canParkVoice && stereoOutputDetected.load() && scene->spreadPre != isSpreadPre()) ||
                   scene->merge.has_value() != chainMerge.active ||
                   scene->branch.has_value() != chainBranch.active;
    size_t tones = 0, matches = 0;
    for (size_t n = 0; n < lanes.size(); ++n) {
      const auto& target = scene->lanes[n];
      counts[n] = lanes[n].size();
      if (counts[n] > kMaxSceneSlotsPerLane)
        return false;
      moveSlots |= target.size() != lanes[n].size();
      // Repositioning only empty slots does not change the signal path.
      size_t position = 0;
      for (const auto& b : lanes[n]) {
        if (b->type == ChainBlockType::INSERT)
          continue;
        ++tones;
        while (position < target.size() && target[position].id.empty())
          ++position;
        routeChanged |= position == target.size() || target[position].id != b->id;
        if (position < target.size())
          ++position;
      }
      for (size_t j = 0; j < target.size(); ++j) {
        const auto& slot = target[j];
        if (slot.id.empty())
          continue;
        auto& source = sources[n][j];
        const ChainBlock* b = nullptr;
        for (size_t m = 0; m < lanes.size() && !b; ++m) {
          for (size_t k = 0; k < lanes[m].size(); ++k) {
            if (lanes[m][k]->id == slot.id) {
              b = lanes[m][k].get();
              source = {m, k, false};
              break;
            }
          }
        }
        if (!b || b->type != slot.type || !b->loaded || b->modelLoading || b->swapFadePending.load())
          return false;
        moveSlots |= source.lane != n || source.position != j;
        if (b->namEngine && b->namEngine->getVoiceCount() != voices)
          rebuild |= !canParkVoice || b->namEngine->getVoiceCapacity() < voices;
        const auto from = kChainSides[source.lane];
        const auto to = kChainSides[n];
        prepareRight |= !stereoEnabled.load() && from == ChainSide::Right &&
                        (scene->stereo || to != ChainSide::Right);
        if (b->type == ChainBlockType::IR && b->convolverStereo && stereoOutputDetected.load()) {
          const bool wasStereo = b->irStereoEnabled && !dualMonoEngaged() &&
                                 (!stereoEnabled.load() || from == ChainSide::Tail) &&
                                 static_cast<int>(source.position) > midChainLimit(from);
          const bool dualMono = !scene->stereo && feed == InputMode::DualMono &&
                                stereoInputDetected.load();
          const bool willBeStereo = slot.irStereo && !dualMono && scene->allowsStereoIr(to, j);
          source.resetIr = wasStereo != willBeStereo;
          resetImage |= source.resetIr;
        }
        ++matches;
      }
    }
    if (tones != matches)
      return false;
    revision = chainRevision.load();
  }

  auto history = captureSceneHistory(revision, counts);
  if (!history.chain.isValid())
    return false;

  // Build just the slot layout away from the render lock. A normal recall
  // never allocates a block, touches a model, or waits for a mute handshake.
  std::array<Lane, kNumLanes> layout;
  if (moveSlots) {
    for (size_t n = 0; n < layout.size(); ++n) {
      layout[n].resize(scene->lanes[n].size());
      for (size_t j = 0; j < layout[n].size(); ++j)
        if (scene->lanes[n][j].id.empty())
          layout[n][j] = std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(),
                                                      ChainBlockType::INSERT);
    }
  }

  ChainHistory::Retired retired;
  std::optional<ChainEditFade> fade;
  if (rebuild || prepareRight || resetImage) {
    fade.emplace(*this, kSwitchFadeSeconds);
    // Audio can stop during the handshake. Land the idle mute before
    // preparing engines, or decline the edit if callbacks are still busy.
    if (!chainEditFadeDone.load() && !isAudioActive())
      requestChainEditFadeAndWait();
    if (!chainEditFadeDone.load())
      return false;
  }
  {
    juce::ScopedLock lock(chainMutex);
    if (scene != scenes.slots[i] || revision != chainRevision.load() ||
        pendingPresetId.isNotEmpty() || audition)
      return false;
    chainHistory.push(std::move(history), {}, &retired);
    deferredMidiScene = -1;
    bool discontinuity = routeChanged;
    // Prepare the old dormant lane before moving any of its engines back
    // into service. A landed edit fade lets the audio thread skip the lock
    // during NAM prewarm and IR worker reset, just like preset restore.
    if (prepareRight)
      prepareChain(lane(ChainSide::Right));
    if (moveSlots) {
      for (size_t n = 0; n < layout.size(); ++n) {
        for (size_t j = 0; j < layout[n].size(); ++j) {
          const auto& source = sources[n][j];
          if (!scene->lanes[n][j].id.empty())
            layout[n][j] = std::move(lanes[source.lane][source.position]);
        }
      }
      lanes.swap(layout);
    }
    for (size_t n = 0; n < lanes.size(); ++n) {
      for (size_t j = 0; j < lanes[n].size(); ++j) {
        const auto& slot = scene->lanes[n][j];
        if (slot.id.empty())
          continue;
        auto& b = *lanes[n][j];
        if (!rebuild && b.namEngine && b.namEngine->getVoiceCount() != voices)
          b.namEngine->selectVoices(voices);
        if (!b.eq.sameSettings(slot.eq)) {
          discontinuity |= (b.enabled || b.sceneTailFrames > 0) &&
                           (b.eq.isActive() || slot.eq.isActive());
          b.eq = slot.eq;
          b.eq.prepare(chainSampleRate());
        }
        if (b.type == ChainBlockType::IR)
          b.irStereoEnabled = slot.irStereo;
        if (sources[n][j].resetIr) {
          b.resetIr();
        }
        if (b.type == ChainBlockType::IR && b.irIsLong && b.enabled && !slot.enabled &&
            b.irLengthBaseSamples > 0) {
          if (b.sceneTailFrames <= 0) {
            b.sceneSend.reset(chainSampleRate(), kSwitchFadeSeconds);
            b.sceneSend.setCurrentAndTargetValue(1.0f);
            b.sceneReturnGain = b.mixSmoother.getCurrentValue() * b.outputGainSmoother.getCurrentValue();
          }
          b.sceneSend.setTargetValue(0.0f);
          b.sceneTailFrames = static_cast<juce::int64>(b.irLengthBaseSamples) *
                                  chainOversampleFactor.load() +
                              static_cast<juce::int64>(std::ceil(kWetFadeSeconds * chainSampleRate()));
        }
        b.enabled = slot.enabled;
        b.normalizeEnabled = slot.normalize;
        b.inputGainNormalized = slot.input;
        b.outputGainNormalized = slot.output;
        b.mixNormalized = slot.mix;
      }
    }
    stereoEnabled.store(scene->stereo);
    spreadPre.store(scene->spreadPre);
    chainBranch = {scene->branch.has_value(), scene->branch.value_or(ChainSide::Left)};
    chainMerge = {scene->merge.has_value(), scene->merge.value_or(ChainSide::Left)};
    if (moveSlots)
      alignLaneLengths();
    const int previousInput = inputMode.load();
    inputMode.store(static_cast<int>(feed));
    enforceBranchInputMode();
    chainHistory.recordSceneInputChange(previousInput, inputMode.load());
    pendingAddSide = activeEditSide();
    if (rebuild && requeueNamEnginesForVoiceCount())
      fade->releaseWhenChainLoadsSettle();
    sceneTransitionPending |= discontinuity && !fade;
    scenes.active = index;
    bumpChainRevision();
  }
  applySceneParameters(scene->params);
  updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
  return true;
}

void TONE3000Processor::applySceneParameters(const juce::ValueTree& values) {
  // Let any current cache read finish before changing APVTS. Release both
  // locks before notifying the host, which may call back into the plugin.
  {
    const juce::SpinLock::ScopedLockType lock(sceneCacheGate);
    sceneParameterGeneration.fetch_add(1);
  }
  applyPresetParameters(values, true);
  sceneParameterGeneration.fetch_add(1);
}
