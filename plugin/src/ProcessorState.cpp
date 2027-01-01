#include "Processor.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "AppData.h"
#include "LegacyParamIds.h"

// #############################
// STATE PERSISTENCE
// #############################

// Machine-wide user settings.
// Shared PropertiesFile for preferences that belong to the machine, not the
// session/preset (multi-core processing, the default A2 size for new
// blocks, and the machine defaults for the calibration and oversampling
// parameters). Same app-data root as PresetManager (AppData.h).
namespace {

constexpr auto kMultiCoreKey = "multiCore";
constexpr auto kNamSlimSizeDefaultKey = "namSlimSizeDefault";
// The loudness match reference, in LUFS (see setMatchReference). Also the
// property name it takes in the project state.
constexpr auto kMatchReferenceKey = "matchReference";

// Plugin Settings parameters that double as machine-wide defaults (see
// Processor.h, isMachineDefaultParameter). Each is stored under its
// parameter id.
constexpr const char* kMachineDefaultParameterIds[] = {"calibrateInput", "inputCalibrationLevel",
                                                       "osEnabled", "osFactor"};

// Process-wide test switch for the constructor's seeding (see
// disableMachineDefaultParametersForTesting).
std::atomic<bool> machineDefaultParametersEnabled{true};

// Magic prefix for the binary ValueTree state format (see getStateInformation).
constexpr char kStateMagic[] = {'T', '3', 'K', 'B'};

// Bump when the TONE3000State tree changes shape. Readers ignore state from a
// newer schema rather than guessing at it.
constexpr int kStateSchemaVersion = 2;

juce::PropertiesFile::Options userSettingsOptions() {
  juce::PropertiesFile::Options options;
  // getDefaultFile() uses applicationName as the filename stem. "preferences"
  // keeps this store distinct from the standalone holder's TONE3000.settings
  // in the same folder: two PropertiesFile instances on one file clobber each
  // other, since each save rewrites the whole file from its in-memory copy.
  options.applicationName = "preferences";
  options.filenameSuffix = ".settings";
  // Only read when folderName is relative; set so getDefaultFile() accepts
  // the options at all on macOS / iOS (it asserts on the legacy default).
  options.osxLibrarySubFolder = "Application Support";
  // The data root as an absolute path (getDefaultFile() takes one verbatim),
  // so the file sits beside the presets and the stash on every platform,
  // including the App Group container on iOS.
  options.folderName = t3k::appdata::root().getFullPathName();
  return options;
}

// Save now and say so when it fails: with an unwritable app-data folder,
// settings silently vanish on every relaunch, and the log's startup snapshot
// ("exists=no" forever) is the only trace (github issue #76). The
// constructor heals the folder (see ensureWritableDir); this keeps the
// write itself honest.
void saveSettingsOrLog(juce::PropertiesFile& settings) {
  if (!settings.saveIfNeeded())
    juce::Logger::writeToLog("[Processor] Couldn't write the settings file: " +
                             settings.getFile().getFullPathName());
}

}  // namespace

juce::File TONE3000Processor::getSettingsFile() {
  return userSettingsOptions().getDefaultFile();
}

juce::PropertiesFile::Options TONE3000Processor::uiPreferencesOptions() {
  // Same folder as the shared settings, own file: the native UI's per-machine
  // preferences get written by the editor on every toggle, and two
  // PropertiesFile instances must never share a file.
  auto options = userSettingsOptions();
  options.applicationName = "ui-preferences";
  return options;
}

bool TONE3000Processor::readPersistedMultiCoreEnabled() {
  return juce::PropertiesFile(userSettingsOptions()).getBoolValue(kMultiCoreKey, true);
}

double TONE3000Processor::readPersistedNamSlimSizeDefault() {
  // 0.0 = lite, the shipped default (see ChainBlock::namSlimSize).
  return juce::jlimit(
      0.0, 1.0,
      juce::PropertiesFile(userSettingsOptions()).getDoubleValue(kNamSlimSizeDefaultKey, 0.0));
}

void TONE3000Processor::setMultiCoreEnabled(bool enabled, bool persist) {
  if (multiCoreEnabled.load() == enabled)
    return;

  // No fade, no lock: the flag only picks serial vs. parallel scheduling for
  // the next callback, and both schedules produce bit-identical audio.
  multiCoreEnabled.store(enabled);
  if (persist) {
    juce::PropertiesFile settings(userSettingsOptions());
    settings.setValue(kMultiCoreKey, enabled);
    saveSettingsOrLog(settings);
  }

  juce::Logger::writeToLog(juce::String("[Processor] Multi-core processing ") +
                           (enabled ? "enabled" : "disabled"));
  bumpChainRevision();
}
void TONE3000Processor::setNamSlimSizeDefault(double slimSize) {
  slimSize = juce::jlimit(0.0, 1.0, slimSize);
  if (namSlimSizeDefault.load() == slimSize)
    return;

  // No fade, no lock: loaded engines are untouched (each block owns its
  // size); this only decides what loadTone stamps on the next new block.
  namSlimSizeDefault.store(slimSize);
  juce::PropertiesFile settings(userSettingsOptions());
  settings.setValue(kNamSlimSizeDefaultKey, slimSize);
  saveSettingsOrLog(settings);

  juce::Logger::writeToLog("[Processor] Default NAM A2 size set to " + juce::String(slimSize));
  bumpChainRevision();
}

bool TONE3000Processor::isMachineDefaultParameter(const juce::String& paramId) {
  for (const auto* id : kMachineDefaultParameterIds)
    if (paramId == id)
      return true;
  return false;
}

void TONE3000Processor::disableMachineDefaultParametersForTesting() {
  machineDefaultParametersEnabled.store(false);
}

void TONE3000Processor::writeMachineDefaultParameter(juce::PropertySet& settings,
                                                     const juce::String& paramId) const {
  auto* p = parameters.getParameter(paramId);
  if (p == nullptr)
    return;
  settings.setValue(paramId, static_cast<double>(p->convertFrom0to1(p->getValue())));
}

void TONE3000Processor::applyMachineDefaultParameters(const juce::PropertySet& settings) {
  juce::String applied;
  for (const auto* id : kMachineDefaultParameterIds) {
    if (!settings.containsKey(id))
      continue;
    auto* p = parameters.getParameter(id);
    if (p == nullptr)
      continue;
    // Out-of-range file values (a hand edit, a future build's wider range)
    // clamp to the parameter's own range through convertTo0to1.
    const auto denormalised = static_cast<float>(settings.getDoubleValue(id));
    p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, p->convertTo0to1(denormalised)));
    applied << (applied.isEmpty() ? "" : ", ") << id << "=" << settings.getValue(id);
  }
  // The loudness match reference is the player's listening level, so a new
  // instance starts from the one in use on this machine. Read strictly: the
  // file holds text, and a value that is not a level leaves things as they
  // are (see matchReferenceFrom).
  if (settings.containsKey(kMatchReferenceKey)) {
    const juce::String stored = settings.getValue(kMatchReferenceKey);
    if (const auto reference = matchReferenceFrom(stored)) {
      setMatchReference(*reference, /*persist=*/false);
      applied << (applied.isEmpty() ? "" : ", ") << kMatchReferenceKey << "=" << stored;
    } else {
      juce::Logger::writeToLog("[Processor] Ignored a loudness match reference that is not a level: \"" +
                               stored + "\"");
    }
  }
  if (applied.isNotEmpty())
    juce::Logger::writeToLog("[Processor] Machine defaults applied: " + applied);
}

std::optional<double> TONE3000Processor::matchReferenceFrom(const juce::var& stored) {
  double value = 0.0;
  if (stored.isDouble() || stored.isInt() || stored.isInt64()) {
    value = static_cast<double>(stored);
  } else if (stored.isString()) {
    // An optional sign, digits with at most one point among them, and
    // nothing else: String::getDoubleValue alone reads "" as 0 and stops
    // quietly at the first character it does not like.
    const juce::String text = stored.toString().trim();
    const int length = text.length();
    int at = (length > 0 && (text[0] == '+' || text[0] == '-')) ? 1 : 0;
    int digits = 0;
    bool point = false;
    for (; at < length; ++at) {
      if (juce::CharacterFunctions::isDigit(text[at]))
        ++digits;
      else if (text[at] == '.' && !point)
        point = true;
      else
        return std::nullopt;
    }
    if (digits == 0)
      return std::nullopt;
    value = text.getDoubleValue();
  } else {
    return std::nullopt;
  }
  if (!std::isfinite(value) || value < kMatchReferenceMin || value > kMatchReferenceMax)
    return std::nullopt;
  return value;
}

std::optional<double> TONE3000Processor::getMatchReference() const {
  const double lufs = matchReference.load();
  return lufs < kNoMatchReference ? std::optional<double>(lufs) : std::nullopt;
}

void TONE3000Processor::writeMatchReferenceDefault(juce::PropertySet& settings) const {
  if (const auto lufs = getMatchReference())
    settings.setValue(kMatchReferenceKey, *lufs);
  else
    settings.removeValue(kMatchReferenceKey);
}

void TONE3000Processor::setMatchReference(std::optional<double> lufs, bool persist) {
  // A value no loudness can take is no reference at all, not one to chase
  // with 24 dB of gain.
  const auto valid = lufs.has_value() ? matchReferenceFrom(*lufs) : std::nullopt;
  const double next = valid.value_or(kNoMatchReference);
  const bool changed = matchReference.exchange(next) != next;
  // The test binary never touches the user's settings file, whichever call
  // gets here (a finished measurement persists too).
  if (persist && machineDefaultParametersEnabled.load()) {
    juce::PropertiesFile settings(userSettingsOptions());
    writeMatchReferenceDefault(settings);
    saveSettingsOrLog(settings);
  }
  if (changed)
    bumpChainRevision();
}

void TONE3000Processor::persistParameterAsMachineDefault(const juce::String& paramId) {
  // Only the Settings-page set: a stray id here would turn a tone parameter
  // into a machine-wide default.
  if (!isMachineDefaultParameter(paramId)) {
    jassertfalse;
    return;
  }
  juce::PropertiesFile settings(userSettingsOptions());
  writeMachineDefaultParameter(settings, paramId);
  saveSettingsOrLog(settings);
}

void TONE3000Processor::seedMachineDefaultParameters() {
  if (!machineDefaultParametersEnabled.load())
    return;
  // Nothing on disk yet: a fresh install runs on the parameter defaults.
  if (!getSettingsFile().existsAsFile())
    return;
  applyMachineDefaultParameters(juce::PropertiesFile(userSettingsOptions()));
}

juce::ValueTree TONE3000Processor::serializeBlockSettings(const ChainBlock& block) {
  juce::ValueTree blockState("ChainBlock");

  blockState.setProperty("id", juce::String(block.id), nullptr);
  blockState.setProperty("type", chainBlockTypeToString(block.type), nullptr);
  blockState.setProperty("enabled", block.enabled, nullptr);
  blockState.setProperty("normalize", block.normalizeEnabled, nullptr);
  blockState.setProperty("slimSize", block.namSlimSize, nullptr);
  blockState.setProperty("irStereo", block.irStereoEnabled, nullptr);
  blockState.setProperty("inputGain", block.inputGainNormalized, nullptr);
  blockState.setProperty("outputGain", block.outputGainNormalized, nullptr);
  blockState.setProperty("mix", block.mixNormalized, nullptr);

  if (block.type != ChainBlockType::INSERT) {
    blockState.setProperty("toneId", block.toneId, nullptr);
    blockState.setProperty("toneJson", block.toneJson, nullptr);
    blockState.setProperty("activeModelId", block.activeModelId, nullptr);
    blockState.appendChild(block.eq.toValueTree(), nullptr);
  }

  return blockState;
}

void TONE3000Processor::applyBlockSettings(ChainBlock& block, const juce::ValueTree& blockState) {
  block.enabled = static_cast<bool>(blockState.getProperty("enabled", true));
  block.normalizeEnabled = static_cast<bool>(blockState.getProperty("normalize", true));
  block.irStereoEnabled = static_cast<bool>(blockState.getProperty("irStereo", true));
  block.inputGainNormalized = static_cast<float>(blockState.getProperty("inputGain", 0.5f));
  block.outputGainNormalized = static_cast<float>(blockState.getProperty("outputGain", 0.5f));
  block.mixNormalized = static_cast<float>(blockState.getProperty("mix", 1.0f));

  // States from before per-block sizes restore as lite (0.0). An engine the
  // restore keeps loaded (see reconcileChainFromTree) retiers in place: the
  // NAM container fast-paths an unchanged tier, and every restore path runs
  // under the chain-edit fade, so a real retier splices in silently.
  block.namSlimSize =
      juce::jlimit(0.0, 1.0, static_cast<double>(blockState.getProperty("slimSize", 0.0)));
  if (block.namEngine != nullptr)
    block.namEngine->setSlimmableSize(block.namSlimSize);

  if (block.type != ChainBlockType::INSERT) {
    // A missing Eq child restores as flat. The restored bands are then
    // designed for the live chain rate: this is the creation funnel for
    // duplicated, pasted and undo/preset-restored blocks, none of which
    // prepareChain has seen.
    block.eq.restoreFromValueTree(blockState.getChildWithName("Eq"));
    prepareBlockForChainRate(block);
  }
}

void TONE3000Processor::serializeChainToTree(
    const std::vector<std::unique_ptr<ChainBlock>>& blocks, juce::ValueTree& chainState,
    bool includeModelData) const {
  for (const auto& live : blocks) {
    // An auditioned tone is not part of the chain: its position stores what
    // it stands in for.
    const ChainBlock* block = committedBlock(*live);
    if (block == nullptr)
      continue;
    juce::ValueTree blockState = serializeBlockSettings(*block);

    if (includeModelData && block->type != ChainBlockType::INSERT) {
      juce::ValueTree cacheState("ModelCache");
      for (const auto& [modelId, modelData] : block->modelCache) {
        // Only models the block's tone still references are persisted: the
        // active model (what the project needs to reopen offline) and, for
        // local tones, the rest of their stored model list. Auditioned
        // catalog models accumulate in the in-memory cache (switchModel
        // collapses toneJson to the active model but never evicts the old
        // bytes); persisting them would write 50-224 MB states nothing can
        // ever read again, which hosts then multiply across autosaves and
        // backups (issue #127).
        if (!block->referencesModel(modelId))
          continue;

        juce::ValueTree cachedModel("CachedModel");
        cachedModel.setProperty("modelId", modelId, nullptr);

        // Raw bytes in a binary var. The ValueTree binary stream writes these
        // verbatim, which matters because this can run with chainMutex held
        // (~8 MB per heavy rig).
        cachedModel.setProperty(
            "data", juce::var(juce::MemoryBlock(modelData.data(), modelData.size())), nullptr);

        cacheState.appendChild(cachedModel, nullptr);
      }
      blockState.appendChild(cacheState, nullptr);

      // A local folder's artwork rides along the same way. Reading it is a
      // use, so the stash GC's liveness stamp is refreshed too.
      const juce::File artwork = localArtworkFile(block->toneVar["local_image"].toString());
      juce::MemoryBlock jpeg;
      if (artwork.loadFileAsData(jpeg)) {
        artwork.setLastModificationTime(juce::Time::getCurrentTime());
        juce::ValueTree artworkState("LocalImage");
        artworkState.setProperty("data", jpeg, nullptr);
        blockState.appendChild(artworkState, nullptr);
      }
    }

    chainState.appendChild(blockState, nullptr);
  }
}

void TONE3000Processor::getStateInformation(juce::MemoryBlock& destData) {
  juce::ValueTree state("TONE3000State");
  const auto params = parameters.copyState();
  // A v1 reader would silently drop an active trim of up to 24 dB.
  // Use the saved parameter, not a second read racing host automation.
  const bool matched = params.getChildWithProperty("id", "matchEnabled").getProperty("value");
  state.setProperty("schemaVersion", matched ? kStateSchemaVersion : 1, nullptr);
  state.appendChild(params, nullptr);

  // Session-only settings. Presets deliberately don't carry these: input
  // mode is I/O routing, editor scale is a workstation preference, and the
  // MIDI map describes the user's rig, not the tone. (Per-block NAM A2
  // sizes ride the chain snapshot below, with presets and undo.)
  state.setProperty("inputMode", inputModeToString(getInputMode()), nullptr);
  state.setProperty("editorScale", editorScale.load(), nullptr);
  state.setProperty("editorStretch", editorStretch.load(), nullptr);
  state.setProperty("editorExtraHeight", editorExtraHeight.load(), nullptr);
  // The loudness match reference is the player's listening level: with the
  // session, never with a preset. Written once there is one.
  if (const auto reference = getMatchReference())
    state.setProperty(kMatchReferenceKey, *reference, nullptr);
  state.appendChild(midiMapper.toValueTree(), nullptr);

  {
    juce::ScopedLock lock(chainMutex);
    state.setProperty("activePresetId", activePresetId, nullptr);
    state.setProperty("activePresetName", activePresetName, nullptr);
    // The same ChainSnapshot tree that undo and presets use, with the
    // referenced models' bytes embedded so the project reopens offline
    // (see serializeChainToTree for what qualifies).
    state.appendChild(captureChainSnapshot(true), nullptr);
  }

  // Magic-prefixed binary ValueTree stream. Binary rather than XML so the
  // embedded model bytes go out verbatim; Base64 in XML costs 100+ ms per
  // host save on a heavy rig.
  juce::MemoryOutputStream out(destData, false);
  out.write(kStateMagic, sizeof(kStateMagic));
  state.writeToStream(out);
  DBG("Plugin state saved successfully");
}

void TONE3000Processor::setStateInformation(const void* data, int sizeInBytes) {
  juce::ValueTree state;
  if (sizeInBytes > static_cast<int>(sizeof(kStateMagic)) &&
      std::memcmp(data, kStateMagic, sizeof(kStateMagic)) == 0) {
    state = juce::ValueTree::readFromData(
        static_cast<const char*>(data) + sizeof(kStateMagic),
        static_cast<size_t>(sizeInBytes) - sizeof(kStateMagic));
  }

  if (!state.isValid()) {
    juce::Logger::writeToLog("[Restore] Failed to parse plugin state (" +
                             juce::String(sizeInBytes) + " bytes)");
    return;
  }

  if (static_cast<int>(state.getProperty("schemaVersion", 1)) > kStateSchemaVersion) {
    juce::Logger::writeToLog("[Restore] State schema is newer than this build; ignoring");
    return;
  }

  const juce::ValueTree snapshot = state.getChildWithName("ChainSnapshot");
  juce::Logger::writeToLog(
      "[Restore] Restoring state (" + juce::String(sizeInBytes) + " bytes, " +
      juce::String(snapshot.getChildWithName("ChainBlocks").getNumChildren()) + " left / " +
      juce::String(snapshot.getChildWithName("RightChainBlocks").getNumChildren()) +
      " right blocks)");

  // Parameter ids an older build wrote are renamed in place before anything
  // reads them (the tree is this call's own copy); the next save writes the
  // current ids.
  juce::ValueTree parameterState = state.getChildWithName("PARAMETERS");
  juce::ValueTree midiState = state.getChildWithName("MidiMappings");
  if (const int renamed = t3k::legacy_ids::migrateParamIds(parameterState, "id") +
                          t3k::legacy_ids::migrateParamIds(midiState, "targetId");
      renamed > 0)
    juce::Logger::writeToLog("[Restore] Renamed " + juce::String(renamed) + " legacy parameter ids");

  // Hosts can re-set state mid-playback (DAW preset browsers), so mute-splice
  // the restore like any structural edit. The mute is held until the restored
  // chain's models settle (deferred release below); the first audible buffers
  // are the finished rig gliding in, never the raw dry input of still-loading
  // blocks.
  //
  // Armed ahead of the parameters, not just ahead of the chain: they land
  // one at a time, and a callback between two of them plays a rig that was
  // never saved. Harmless for most pairs, not for the Output level and the
  // loudness match trim, which a state can trade against each other (Output
  // down 24 dB, the trim up 24 dB): with one restored and the other not yet,
  // the output is 24 dB hot. Under the mute nobody hears the in-between, and
  // the output stage comes back up on the finished pair (see processBlock).
  supersedeStagedPreset();
  ChainEditFade editFade(*this);

  if (parameterState.isValid()) {
    parameters.replaceState(parameterState);
    DBG("Parameters restored from state");
  }

  inputMode.store(static_cast<int>(
      inputModeFromString(state.getProperty("inputMode").toString())));

  // Older projects have no editorScale; keep the 1x default. The editor
  // clamps to its supported range when it reads this.
  editorScale.store(static_cast<double>(state.getProperty("editorScale", 1.0)));
  // Older projects were aspect-locked: no stretch.
  editorStretch.store(static_cast<int>(state.getProperty("editorStretch", 0)));
  // Default matches the UI's default-visible hint bar (see Processor.h).
  editorExtraHeight.store(static_cast<int>(state.getProperty("editorExtraHeight", 36)));

  // A state that carries a loudness match reference brings it along. One
  // without (saved before the feature, or before the player set one), or
  // with something that is not a level in its place, leaves this instance's
  // as it is, which is the machine-wide one: the level the player's presets
  // were matched to must not vanish with an older project.
  if (const auto reference = matchReferenceFrom(state.getProperty(kMatchReferenceKey)))
    setMatchReference(*reference, /*persist=*/false);

  // A missing child clears the map; a project without mappings must not
  // inherit the previous session's.
  midiMapper.restoreFromValueTree(midiState);

  // A project load is a reconciling restore: matching blocks keep their
  // loaded engines, everything else decodes its embedded model bytes and
  // loads in the background. No synchronous model prepare under the chain
  // lock. (The mute it splices under was armed above, ahead of the
  // parameters.)
  Lane retired;  // destroyed after the lock; see restoreChainSnapshot
  {
    juce::ScopedLock lock(chainMutex);

    retired = restoreChainSnapshot(snapshot);  // updates latency, bumps revision

    pendingAddSide = ChainSide::Left;
    activePresetId = state.getProperty("activePresetId").toString();
    activePresetName = state.getProperty("activePresetName").toString();
    // A project/state load replaces the whole session; undoing across it
    // would resurrect chains the user never saw in this session.
    chainHistory.clear();
    parkedChainHistory.clear();
    // Likewise the A/B compare slots: the restored rig is rig A, alone.
    compareSlots = {};
    compareLive = 0;
    comparePending = -1;
  }

  editFade.releaseWhenChainLoadsSettle();

  // Tell the host the whole parameter set may have moved. CLAP requires an
  // explicit CLAP_PARAM_RESCAN_VALUES after a state load (clap-juce-extensions
  // maps programChanged to exactly that); VST3/AU hosts drive their own state
  // restores and treat this as a harmless values refresh.
  //
  // Not in the AU wrapper. Its only caller is the host's own restore
  // (RestoreState), during which JUCE holds back every AU event; this one
  // would go out anyway, as ClassInfo and PresentPreset property changes
  // from inside the host's ClassInfo set. Logic can crash handling those
  // while a project is still loading (issue #278).
  if (wrapperType != wrapperType_AudioUnit)
    updateHostDisplay(ChangeDetails{}.withProgramChanged(true));

  DBG("Plugin state restored successfully");
}
