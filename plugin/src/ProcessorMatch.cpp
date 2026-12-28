#include "Processor.h"

#include <cmath>

// #############################
// LOUDNESS MATCH (measured output level trim)
// #############################
//
// The workflow is two presses with real playing in between, like Auto
// Balance: set the reference on a tone at the level you like, then match
// any other tone, IR or preset to it. Each press listens to a little over
// three seconds of playing (LoudnessMatch.h has the measurement and why it
// keys on the instrument), and the result is applied here on the message
// thread: a reference is stored, a match becomes the matchTrim parameter.
//
// A reading belongs to the rig it was taken from. A window is only armed on
// a rig that is whole (no model still loading, no switch staging), and its
// result is only applied if the chain and every parameter are what they were
// when it was armed: a tone swapped mid-window, or Output raised between the
// last note and the result being collected, would otherwise land a trim
// computed for something the player is no longer hearing.
//
// The audio thread's share is the tap at the end of processBlock and the
// trim riding the output gain there. Nothing here runs on it.

namespace {

// The poll gives up on a window this long after it was armed. The window
// times itself out in samples heard; with no audio callbacks running that
// count never moves, and the UI would sit on "Listening" until cancelled.
constexpr juce::uint32 kMatchMeasureStallMs =
    static_cast<juce::uint32>(LoudnessMatch::kTimeoutSeconds * 1000.0) + 5000;

// Shortfalls under this are a match (the trim parameter itself steps by
// 0.01 dB): nothing worth telling the player about.
constexpr float kMatchShortfallFloorDb = 0.05f;

const char* matchMeasureName(TONE3000Processor::MatchMeasure kind) {
  return kind == TONE3000Processor::MatchMeasure::Reference ? "reference" : "match";
}

// Set from the message thread as one host gesture, like the auto balance
// and auto align results.
void setAsGesture(juce::RangedAudioParameter* param, float normalised) {
  if (param == nullptr)
    return;
  param->beginChangeGesture();
  param->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, normalised));
  param->endChangeGesture();
}

}  // namespace

std::vector<float> TONE3000Processor::allParameterValues() const {
  std::vector<float> values;
  const auto& all = juce::AudioProcessor::getParameters();
  values.reserve(static_cast<size_t>(all.size()));
  for (const auto* param : all)
    values.push_back(param->getValue());
  return values;
}

bool TONE3000Processor::matchMeasureDisturbed() const {
  // Block gain, mix and EQ drags aren't host parameters. Their chain
  // revision only advances once the gesture settles. The pending edit also
  // catches automation that moved away and back between two polls.
  return pendingParamBumpAt.load() != 0 || chainRevision.load() != matchMeasureRevision ||
         allParameterValues() != matchMeasureParams;
}

bool TONE3000Processor::startMatchMeasure(MatchMeasure kind) {
  // A bounce must come out the same every time: no measurement, and so no
  // parameter set by one, while the host renders offline.
  if (isNonRealtime())
    return false;
  // A match needs something to aim for. (The UI offers the reference first.)
  if (kind == MatchMeasure::Match && !getMatchReference().has_value())
    return false;
  {
    // The rig has to be whole: a model still loading plays dry until it
    // lands, and a switch that is staging or splicing is about to replace
    // what the window would hear.
    juce::ScopedLock lock(chainMutex);
    if (pendingPresetId.isNotEmpty() || comparePending >= 0 || chainEditFadePending.load())
      return false;
    for (const auto& l : lanes)
      for (const auto& block : l)
        if (block->modelLoading)
          return false;
  }

  // A parameter gesture that ended just before the press still owes its
  // deferred revision bump. Taken now, so it is not mistaken for a change
  // under the window.
  if (pendingParamBumpAt.exchange(0) != 0)
    bumpChainRevision();
  matchMeasureRevision = chainRevision.load();
  matchMeasureParams = allParameterValues();
  matchMeasureKind = kind;
  matchMeasureStartMs = juce::Time::getMillisecondCounter();
  loudnessMatch.arm();
  return true;
}

void TONE3000Processor::cancelMatchMeasure() { loudnessMatch.cancel(); }

juce::var TONE3000Processor::pollMatchMeasure() {
  juce::DynamicObject::Ptr obj = new juce::DynamicObject();
  obj->setProperty("kind", matchMeasureName(matchMeasureKind));
  const auto finish = [&obj](const char* state) {
    obj->setProperty("state", state);
    return juce::var(obj.get());
  };

  // The phase is read once and every branch answers for it. In particular a
  // window that closes right after this read is still reported as listening,
  // so the poller comes back for the result instead of taking "idle" for an
  // answer and leaving it uncollected.
  const auto phase = loudnessMatch.phase();
  if (phase == LoudnessMatch::Phase::Idle)
    return finish("idle");

  // The rig moved under the window (or the host went offline): whatever was
  // or would be measured is not this rig's. Nothing is applied.
  if (isNonRealtime() || matchMeasureDisturbed()) {
    loudnessMatch.cancel();
    juce::Logger::writeToLog("[Match] Measurement dropped: the rig changed while it listened");
    return finish("changed");
  }

  if (phase == LoudnessMatch::Phase::TimedOut)
    return finish(loudnessMatch.takeTimeout() ? "timeout" : "idle");

  if (phase == LoudnessMatch::Phase::Armed || phase == LoudnessMatch::Phase::Listening) {
    if (juce::Time::getMillisecondCounter() - matchMeasureStartMs > kMatchMeasureStallMs) {
      loudnessMatch.cancel();
      return finish("timeout");
    }
    obj->setProperty("progress", static_cast<double>(loudnessMatch.progress()));
    return finish("listening");
  }

  // Measured. A cancel that got there first (a restore on another thread)
  // owns the phase, and the reading is not ours to apply.
  LoudnessMatch::Reading reading;
  if (!loudnessMatch.takeReading(reading))
    return finish("idle");

  auto* enabledParam = parameters.getParameter("matchEnabled");
  auto* trimParam = parameters.getParameter("matchTrim");
  const bool enabled = paramRefs.matchEnabled->load() >= 0.5f;

  if (matchMeasureKind == MatchMeasure::Reference) {
    // The meter takes the trim back out of what it hears, so the level the
    // player heard and chose is the reading plus the trim in force.
    const float trimInForce = enabled ? paramRefs.matchTrim->load() : 0.0f;
    const double reference = juce::jlimit(kMatchReferenceMin, kMatchReferenceMax,
                                          reading.loudnessLufs + static_cast<double>(trimInForce));
    setMatchReference(reference);
    obj->setProperty("loudness", reference);
    // A reference that already peaks over the ceiling is one most matches
    // will have to stop short of. Worth knowing before matching to it.
    const float peakDb = reading.peakDb + trimInForce;
    const bool overCeiling = LoudnessMatch::overCeiling(peakDb);
    if (overCeiling)
      obj->setProperty(peakDb > 0.0f ? "clips" : "lowHeadroom", true);
    juce::Logger::writeToLog("[Match] Reference set to " + juce::String(reference, 1) + " LUFS" +
                             (overCeiling ? " (its loudest playing is over the ceiling)" : ""));
    return finish("done");
  }

  const auto reference = getMatchReference();
  if (!reference.has_value())
    return finish("idle");  // cleared while the window listened: nothing to aim for

  auto decision = LoudnessMatch::decide(*reference, reading);
  if (trimParam != nullptr) {
    setAsGesture(trimParam, trimParam->convertTo0to1(decision.trimDb));
    // Report the level actually held by the parameter.
    decision.setAppliedTrim(trimParam->convertFrom0to1(trimParam->getValue()), *reference, reading);
  }
  // A trim nobody hears is no match: the stage comes on with it.
  if (!enabled)
    setAsGesture(enabledParam, 1.0f);

  const float trimDb = decision.trimDb;
  obj->setProperty("trimDb", trimDb);
  obj->setProperty("loudness", reading.loudnessLufs + trimDb);
  if (std::abs(decision.shortfallDb) >= kMatchShortfallFloorDb) {
    obj->setProperty("shortDb", decision.shortfallDb);
    obj->setProperty("limit", decision.headroomLimited ? "headroom" : "range");
  }
  // Even the largest cut can leave the peak above the -1 dBFS ceiling.
  if (decision.clips)
    obj->setProperty(reading.peakDb + trimDb > 0.0f ? "clips" : "lowHeadroom", true);
  juce::Logger::writeToLog(
      "[Match] Trim " + juce::String(trimDb, 2) + " dB (tone " +
      juce::String(reading.loudnessLufs, 1) + " LUFS, peak " + juce::String(reading.peakDb, 1) +
      " dBFS, reference " + juce::String(*reference, 1) + " LUFS" +
      (decision.headroomLimited
           ? ", held " + juce::String(decision.shortfallDb, 1) + " dB short by headroom"
           : juce::String(decision.rangeLimited ? ", at the end of the trim's range" : "")) +
      (decision.clips ? "; still over the ceiling: lower Output)" : ")"));
  return finish("done");
}

// #############################
// A/B COMPARE
// #############################
//
// Two rigs, one click apart. A slot is a preset tree held in memory, so a
// flip is a preset switch in everything but where the tree comes from: the
// engines the other rig needs are built while this one keeps playing, then
// spliced in under one short mute (see "Gapless preset switching" in
// ProcessorPresets.cpp), and blocks the two rigs share keep their engines.
// Each slot carries its own match trim, which is what makes the comparison
// an equal-level one once both rigs have been matched to the reference.
//
// The render thread is the constraint. Storing a rig copies its model bytes
// under chainMutex, which the audio thread waits on unless the chain-edit
// mute has landed. So the rig being left is stored inside the splice
// (applyPreset), where the mute already holds; it is stored only if it was
// touched since its slot last held it (compareSlotIsCurrent), so flipping
// between two rigs copies nothing; and the one capture that has no splice
// to ride, the first toggle's, keeps the lock for the bytes alone.

TONE3000Processor::CompareSlot TONE3000Processor::captureCompareSlot() const {
  struct ModelBytes {
    juce::String blockId;
    int modelId = 0;
    std::vector<uint8_t> bytes;
  };
  std::vector<ModelBytes> models;
  CompareSlot slot;
  juce::String presetName;
  {
    juce::ScopedLock lock(chainMutex);
    slot.settings = captureChainSnapshot(false);
    for (const auto& l : lanes) {
      for (const auto& live : l) {
        // As in serializeChainToTree: an auditioned tone is not the rig, and
        // only the models the block's tone still references are kept.
        const ChainBlock* block = committedBlock(*live);
        if (block == nullptr || block->type == ChainBlockType::INSERT)
          continue;
        for (const auto& [modelId, bytes] : block->modelCache)
          if (block->referencesModel(modelId))
            models.push_back({juce::String(block->id), modelId, bytes});
      }
    }
    slot.presetId = activePresetId;
    presetName = activePresetName;
  }
  slot.params = presetParameterValues();

  // The tree a restore reads: the settings with each block's bytes as its
  // ModelCache, the shape a preset file has. Built out here; the lock above
  // paid for one copy of the bytes and nothing else.
  juce::ValueTree snapshot = slot.settings.createCopy();
  for (const ChainSide side : kChainSides) {
    for (auto blockState : snapshot.getChildWithName(chainSideTreeName(side))) {
      if (!blockState.hasType("ChainBlock"))
        continue;
      const juce::String blockId = blockState.getProperty("id").toString();
      juce::ValueTree cache("ModelCache");
      for (auto& model : models) {
        if (model.blockId != blockId)
          continue;
        juce::ValueTree cached("CachedModel");
        cached.setProperty("modelId", model.modelId, nullptr);
        cached.setProperty(
            "data", juce::var(juce::MemoryBlock(model.bytes.data(), model.bytes.size())), nullptr);
        cache.appendChild(cached, nullptr);
        std::vector<uint8_t>().swap(model.bytes);
      }
      if (cache.getNumChildren() > 0)
        blockState.appendChild(cache, nullptr);
    }
  }

  juce::ValueTree preset(PresetManager::kPresetTag);
  preset.setProperty("schemaVersion", 1, nullptr);
  preset.setProperty("name", presetName, nullptr);
  preset.appendChild(snapshot, nullptr);
  preset.appendChild(capturePresetParams(), nullptr);
  slot.preset = preset;
  return slot;
}

bool TONE3000Processor::compareSlotIsCurrent(const CompareSlot& slot) const {
  if (!slot.preset.isValid())
    return false;
  juce::ValueTree live;
  juce::String presetId, presetName;
  {
    juce::ScopedLock lock(chainMutex);
    live = captureChainSnapshot(false);
    presetId = activePresetId;
    presetName = activePresetName;
  }
  if (presetId != slot.presetId || presetName != slot.preset.getProperty("name").toString() ||
      !live.isEquivalentTo(slot.settings))
    return false;

  // A restore sets each parameter from its stored real-unit value, which
  // can come back a rounding step off: equal within what no knob can dial.
  const auto params = presetParameterValues();
  if (params.size() != slot.params.size())
    return false;
  for (size_t i = 0; i < params.size(); ++i)
    if (std::abs(params[i] - slot.params[i]) > 1.0e-5f)
      return false;
  return true;
}

void TONE3000Processor::toggleCompareSlot() {
  int target = 0;
  bool alreadyLive = false;
  CompareSlot incoming;
  {
    juce::ScopedLock lock(chainMutex);
    target = 1 - compareSlotShown();
    alreadyLive = target == compareLive;
    if (!alreadyLive)
      incoming = compareSlots[static_cast<size_t>(target)];
  }

  if (alreadyLive) {
    // Flipped back before the switch away landed: that switch stands down
    // and the rig that never stopped playing stays.
    supersedeStagedPreset();
    return;
  }

  if (!incoming.preset.isValid()) {
    // The first toggle: there is no other rig yet. This one is stored as
    // the slot being left and the other slot becomes the live one, so it
    // starts as the same rig and nothing is switched or heard.
    CompareSlot baseline = captureCompareSlot();
    {
      juce::ScopedLock lock(chainMutex);
      std::swap(compareSlots[static_cast<size_t>(compareLive)], baseline);
      std::swap(chainHistory, parkedChainHistory);
      compareInput = getInputMode();
      compareLive = target;
      bumpChainRevision();
    }
    return;  // what the slot held before dies here, outside the lock
  }

  switchToPreset(incoming.presetId, incoming.preset, target);
}
