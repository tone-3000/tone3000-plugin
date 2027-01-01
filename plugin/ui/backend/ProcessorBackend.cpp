#include "ProcessorBackend.h"

#include "T3kConfig.h"
#include "PickerDocument.h"

#include "WindowKeyEvents.h"
#include "services/UiPrefs.h"

namespace t3k::ui {
namespace {
constexpr auto kLiveSetlists = "t3k.live.setlists";
}

ProcessorBackend::ProcessorBackend(TONE3000Processor& processor, juce::Component& peerHost)
    : processor_(processor), peerHost_(peerHost) {
  // Bespoke audio settings (standalone only): the controller listens to the
  // device manager and pushes changes; stores re-pull state on the event.
  if (StandaloneAudioSettings::isAvailable())
    audioSettings_ = std::make_unique<StandaloneAudioSettings>(processor_, [this] {
      listeners.call([](Listener& l) { l.audioDeviceChanged(); });
    });

  // MIDI map push (all builds): learn commits, removals and state restores
  // land as one event so the settings UI re-pulls instead of polling.
  processor_.midiMapper.onChanged = [this] {
    listeners.call([](Listener& l) { l.midiMapChanged(); });
  };
  processor_.midiMapper.onTunerToggle = [this] {
    listeners.call([](Listener& l) { l.tunerToggleRequested(); });
  };
}

ProcessorBackend::~ProcessorBackend() {
  masterReference.clear();
  // The mapper outlives the editor (it's the processor's): detach our hooks.
  processor_.midiMapper.onChanged = nullptr;
  processor_.midiMapper.onTunerToggle = nullptr;
  // Tear down the audio settings controller before the listeners it reports to.
  audioSettings_.reset();
  // The tuner and block spectrum analyzers are only useful while the UI is
  // visible; stop feeding them when the editor goes away.
  processor_.setTunerEnabled(false);
  processor_.disableAllBlockSpectrums();
}

juce::RangedAudioParameter* ProcessorBackend::parameter(const juce::String& id) {
  return processor_.parameters.getParameter(id);
}

// Chain state / history
juce::var ProcessorBackend::getChainState(int knownRevision) {
  return processor_.getChainState(knownRevision);
}
juce::uint32 ProcessorBackend::chainRevision() { return processor_.getCurrentChainRevision(); }
bool ProcessorBackend::undoChain() { return processor_.undoChain(); }
bool ProcessorBackend::redoChain() { return processor_.redoChain(); }
bool ProcessorBackend::resetToDefault() { return processor_.resetToDefault(); }

// Chain mutations
std::string ProcessorBackend::loadTone(const juce::String& toneJson,
                                       const std::string& targetInsertId) {
  return processor_.loadTone(toneJson, targetInsertId);
}
juce::var ProcessorBackend::loadLocalTonePath(const juce::File& source,
                                              const std::string& targetInsertId) {
  return processor_.loadLocalTonePath(source, targetInsertId);
}
Backend::LocalToneLoader ProcessorBackend::localToneLoader(const std::string& targetInsertId) {
  juce::WeakReference<ProcessorBackend> self(this);
#if JUCE_ANDROID
  const auto destination = processor_.localToneTarget(targetInsertId);
  if (!destination) return {};
  return [self, target = *destination](const juce::Array<juce::URL>& sources, LocalToneDone done) {
    if (self == nullptr) return;
    if (!juce::Thread::launch([self, target, sources, done] {
          auto selection = TONE3000Processor::readLocalToneUrls(sources);
          juce::MessageManager::callAsync([self, target, files = std::move(selection), done] {
            if (self != nullptr) done(self->processor_.applyLocalToneFiles(files, target));
          });
        }))
      done({});
  };
#else
  return [self, targetInsertId](const juce::Array<juce::URL>& sources, LocalToneDone done) {
    if (self != nullptr) done(self->processor_.loadLocalToneUrls(sources, targetInsertId));
  };
#endif
}
bool ProcessorBackend::swapTone(const std::string& blockId, const juce::String& toneJson) {
  return processor_.swapTone(blockId, toneJson);
}
bool ProcessorBackend::beginAudition(const juce::String& toneJson, const std::string& targetId) {
  return processor_.beginAudition(toneJson, targetId);
}
bool ProcessorBackend::commitAudition() { return processor_.commitAudition(); }
bool ProcessorBackend::cancelAudition() { return processor_.cancelAudition(); }
bool ProcessorBackend::refreshToneMetadata(const juce::String& toneJson) {
  return processor_.refreshToneMetadata(toneJson);
}
bool ProcessorBackend::switchModel(const std::string& blockId, int modelId, const juce::var& model) {
  return processor_.switchModel(blockId, modelId, model);
}
bool ProcessorBackend::retryModelLoad(const std::string& blockId) {
  return processor_.retryModelLoad(blockId);
}
bool ProcessorBackend::removeChainBlock(const std::string& blockId) {
  return processor_.removeChainBlock(blockId);
}
bool ProcessorBackend::reorderChainBlocks(const std::vector<std::string>& newOrder) {
  return processor_.reorderChainBlocks(newOrder);
}
bool ProcessorBackend::moveBlockToChain(const std::string& blockId, const juce::String& side,
                                        int index) {
  return processor_.moveBlockToChain(blockId, side, index);
}
std::string ProcessorBackend::duplicateChainBlock(const std::string& blockId,
                                                  const juce::String& side, int index) {
  return processor_.duplicateChainBlock(blockId, side, index);
}
bool ProcessorBackend::copyChainBlock(const std::string& blockId) {
  return processor_.copyChainBlock(blockId);
}
std::string ProcessorBackend::pasteChainBlock(const juce::String& side, int index) {
  return processor_.pasteChainBlock(side, index);
}
bool ProcessorBackend::swapChains() { return processor_.swapChains(); }
bool ProcessorBackend::setChainBranch(const juce::String& side, const std::string& afterBlockId) {
  return processor_.setChainBranch(side, afterBlockId);
}
bool ProcessorBackend::clearChainBranch() { return processor_.clearChainBranch(); }
bool ProcessorBackend::setChainMerge(const juce::String& side, const std::string& afterBlockId) {
  return processor_.setChainMerge(side, afterBlockId);
}
bool ProcessorBackend::clearChainMerge() { return processor_.clearChainMerge(); }
void ProcessorBackend::setStereoMode(bool enabled) { processor_.setStereoMode(enabled); }
void ProcessorBackend::setSpreadPre(bool pre) { processor_.setSpreadPre(pre); }
void ProcessorBackend::setInputMode(const juce::String& mode) {
  processor_.setInputMode(TONE3000Processor::inputModeFromString(mode));
}
void ProcessorBackend::setActiveEditChain(const juce::String& side) {
  processor_.setActiveEditChain(side);
}
void ProcessorBackend::setNamSlimSizeDefault(double slimSize) {
  processor_.setNamSlimSizeDefault(slimSize);
}
void ProcessorBackend::setMultiCore(bool enabled) { processor_.setMultiCoreEnabled(enabled); }
void ProcessorBackend::persistParamAsMachineDefault(const juce::String& id) {
  processor_.persistParameterAsMachineDefault(id);
}

// Per-block params / EQ / spectrum
bool ProcessorBackend::setBlockParam(const std::string& blockId, const juce::String& param,
                                     double value) {
  return processor_.setBlockParam(blockId, param, value);
}
bool ProcessorBackend::setBlockSlimSize(const std::string& blockId, double slimSize) {
  return processor_.setBlockSlimSize(blockId, slimSize);
}
bool ProcessorBackend::setBlockIrStereo(const std::string& blockId, bool stereo) {
  return processor_.setBlockIrStereo(blockId, stereo);
}
bool ProcessorBackend::setBlockEqBand(const std::string& blockId, int bandIndex,
                                      const juce::var& band) {
  return band.isObject() && processor_.setBlockEqBand(blockId, bandIndex, band);
}
bool ProcessorBackend::setBlockEqEnabled(const std::string& blockId, bool enabled) {
  return processor_.setBlockEqEnabled(blockId, enabled);
}
bool ProcessorBackend::setBlockEqPre(const std::string& blockId, bool pre) {
  return processor_.setBlockEqPre(blockId, pre);
}
bool ProcessorBackend::resetBlockEq(const std::string& blockId) {
  return processor_.resetBlockEq(blockId);
}
bool ProcessorBackend::setBlockSpectrumEnabled(const std::string& blockId, bool enabled) {
  return processor_.setBlockSpectrumEnabled(blockId, enabled);
}
juce::var ProcessorBackend::getBlockSpectrum(const std::string& blockId) {
  return processor_.getBlockSpectrum(blockId);
}

// Presets
juce::var ProcessorBackend::getPresetList() { return processor_.getPresetList(); }
juce::var ProcessorBackend::savePreset(const juce::String& name) {
  return processor_.savePreset(name);
}
bool ProcessorBackend::loadPreset(const juce::String& presetId) {
  return processor_.loadPreset(presetId);
}
bool ProcessorBackend::renamePreset(const juce::String& presetId, const juce::String& newName) {
  return processor_.renamePreset(presetId, newName);
}
bool ProcessorBackend::deletePreset(const juce::String& presetId) {
  return processor_.deletePreset(presetId);
}
bool ProcessorBackend::movePreset(const juce::String& presetId, int delta) {
  return processor_.movePreset(presetId, delta);
}

void ProcessorBackend::exportPresetBackup(const juce::File& file, PresetExportDone done) {
  // The worker owns a file-store copy, never an editor or processor pointer.
  processor_.queuePresetTransfer([store = processor_.presetStoreForTransfer(), file, done = std::move(done)] {
    // A worker must not consume change notifications from the editors'
    // shared copy. They will pick up external changes at their next sync.
    PrefsFile local(true);
    UiPrefs prefs(&local.file, &local.lock);
    juce::String sets, warning;
    const bool read = prefs.readCurrent(kLiveSetlists, sets);
    const auto result = store.exportBackup(file, sets, &warning);
    if (!read) {
      if (warning.isEmpty()) warning = "Exported presets only.";
      if (!warning.endsWithChar('.')) warning += ".";
      warning += " Setlists unavailable.";
    }
    juce::MessageManager::callAsync([done, result, warning] { done(result, warning); });
  });
}

void ProcessorBackend::importPresets(const juce::Array<juce::URL>& urls, PresetTransferDone done) {
  // The processor drains its own worker before destruction, independently
  // of whether the editor that started the import still exists.
  processor_.queuePresetTransfer([store = processor_.presetStoreForTransfer(), urls, owner = &processor_,
                                  done = std::move(done)] {
    // Keep the bookmarked URLs alive and open them through URL, not File: on
    // iOS an iCloud/Files document may be outside the app's sandbox.
    const auto result = [&]() -> juce::Result {
      constexpr juce::int64 maxBytes = 2LL * 1024 * 1024 * 1024;
      juce::OwnedArray<juce::TemporaryFile> copies;
      juce::Array<juce::File> files;
      for (const auto& url : urls) {
        if (juce::ThreadPoolJob::getCurrentThreadPoolJob()->shouldExit())
          return juce::Result::fail("Import cancelled.");
#if JUCE_ANDROID
        const auto name = url.getFileName();
        if (!name.endsWithIgnoreCase(".zip") && !name.endsWithIgnoreCase(".t3kpreset"))
          return juce::Result::fail("Select a .zip or .t3kpreset file.");
#endif
        auto input = t3k::picker::open(url);
        if (!input) return juce::Result::fail("Could not open " + url.getFileName());
        const auto local = copies.add(new juce::TemporaryFile())->getFile();
        juce::FileOutputStream output(local);
        if (!output.openedOk()) return juce::Result::fail("Could not create the import file.");
        juce::int64 size = 0;
        while (size <= maxBytes && !input->isExhausted()) {
          if (juce::ThreadPoolJob::getCurrentThreadPoolJob()->shouldExit())
            return juce::Result::fail("Import cancelled.");
          const auto count = output.writeFromInputStream(*input, std::min<juce::int64>(1024 * 1024, maxBytes + 1 - size));
          if (count <= 0) break;
          size += count;
        }
        output.flush();
        if (size > maxBytes || output.getStatus().failed())
          return juce::Result::fail(url.getFileName() + " is too large or could not be read.");
        files.add(local);
      }
      PrefsFile local(true);
      UiPrefs prefs(&local.file, &local.lock);
      PresetManager::Setlists sets;
      const bool read = prefs.readCurrent(kLiveSetlists, sets.snapshot);
      if (read)
        sets.replace = [&](const juce::String& next) {
          return prefs.replaceIfCurrent(kLiveSetlists, sets.snapshot, next);
        };
      return store.importPresets(files, sets);
    }();
    // A concurrent refresh may have observed additions subsequently rolled back.
    owner->presetsImported();
    juce::MessageManager::callAsync([done, result] { done(result); });
  });
}

// Audio device settings (standalone only)
juce::var ProcessorBackend::getAudioDeviceState() {
  return withAudioSettings([](auto& s) { return s.getState(); });
}
juce::var ProcessorBackend::setAudioDeviceType(const juce::String& typeName) {
  return withAudioSettings([&](auto& s) { return s.setDeviceType(typeName); });
}
juce::var ProcessorBackend::setAudioDevice(const juce::String& kind, const juce::String& name) {
  return withAudioSettings([&](auto& s) { return s.setDevice(kind, name); });
}
juce::var ProcessorBackend::setAudioInputChannels(const juce::Array<juce::var>& indices) {
  return withAudioSettings([&](auto& s) { return s.setInputChannels(indices); });
}
juce::var ProcessorBackend::setAudioOutputPair(int pairIndex) {
  return withAudioSettings([&](auto& s) { return s.setOutputPair(pairIndex); });
}
juce::var ProcessorBackend::setAudioSampleRate(double rate) {
  return withAudioSettings([&](auto& s) { return s.setSampleRate(rate); });
}
juce::var ProcessorBackend::setAudioBufferSize(int samples) {
  return withAudioSettings([&](auto& s) { return s.setBufferSize(samples); });
}
juce::var ProcessorBackend::setHearYourself(bool hear) {
  return withAudioSettings([&](auto& s) { return s.setHearYourself(hear); });
}
juce::var ProcessorBackend::playTestTone() {
  return withAudioSettings([](auto& s) { return s.playTestTone(); });
}
juce::var ProcessorBackend::openAudioControlPanel() {
  return withAudioSettings([](auto& s) { return s.openControlPanel(); });
}
juce::var ProcessorBackend::restartAudioDevice() {
  return withAudioSettings([](auto& s) { return s.restartDevice(); });
}
juce::var ProcessorBackend::openMicSettings() {
  return withAudioSettings([](auto& s) { return s.openMicSettings(); });
}
juce::var ProcessorBackend::setMidiInputEnabled(const juce::String& id, bool enabled) {
  return withAudioSettings([&](auto& s) { return s.setMidiInputEnabled(id, enabled); });
}
juce::var ProcessorBackend::openBluetoothMidiPairing() {
  return withAudioSettings([](auto& s) { return s.openBluetoothMidiPairing(); });
}
void ProcessorBackend::setAudioInputMetering(bool enabled) {
  if (audioSettings_ != nullptr) audioSettings_->setInputMetering(enabled);
}
juce::var ProcessorBackend::getAudioInputLevels() {
  return withAudioSettings([](auto& s) { return s.getInputLevels(); });
}

// MIDI mapping
juce::var ProcessorBackend::getMidiMapState() { return processor_.midiMapper.getState(); }
void ProcessorBackend::setMidiChannelFilter(int channel) {
  processor_.midiMapper.setChannelFilter(channel);
}
void ProcessorBackend::startMidiLearn(const juce::String& targetId) {
  processor_.midiMapper.startLearn(targetId);
}
void ProcessorBackend::cancelMidiLearn() { processor_.midiMapper.cancelLearn(); }
bool ProcessorBackend::removeMidiMapping(const juce::String& targetId) {
  return processor_.midiMapper.removeMapping(targetId);
}
bool ProcessorBackend::setMidiCcMapping(const juce::String& targetId, int cc) {
  return processor_.midiMapper.setCcMapping(targetId, cc);
}

// Meters / tuner / auto-measure
juce::var ProcessorBackend::getMeterLevels() { return processor_.getMeterLevels(); }
void ProcessorBackend::setTunerEnabled(bool enabled) { processor_.setTunerEnabled(enabled); }
void ProcessorBackend::setTunerMuted(bool muted) { processor_.setTunerMuted(muted); }
juce::var ProcessorBackend::getTunerReading() { return processor_.getTunerReading(); }
void ProcessorBackend::startAutoBalance() { processor_.startAutoBalance(); }
void ProcessorBackend::cancelAutoBalance() { processor_.cancelAutoBalance(); }
juce::var ProcessorBackend::pollAutoBalance() { return processor_.pollAutoBalance(); }
void ProcessorBackend::startAutoOffset() { processor_.startAutoOffset(); }
void ProcessorBackend::cancelAutoOffset() { processor_.cancelAutoOffset(); }
juce::var ProcessorBackend::pollAutoOffset() { return processor_.pollAutoOffset(); }

// Misc
juce::String ProcessorBackend::pluginVersion() { return config::kPluginVersion; }
juce::String ProcessorBackend::uniqueDeviceId() { return juce::SystemStats::getUniqueDeviceID(); }
void ProcessorBackend::setAccessToken(const juce::String& token) {
  processor_.setAccessToken(token, config::kApiOrigin);
}
void ProcessorBackend::copyToClipboard(const juce::String& text) {
  juce::SystemClipboard::copyTextToClipboard(text);
}

bool ProcessorBackend::copyLogs() {
  const juce::File logFile = TONE3000Processor::getLogFile();
  if (!logFile.existsAsFile()) return false;
  // Ship only the tail so we never dump a multi-MB file onto the clipboard.
  juce::String text = logFile.loadFileAsString();
  constexpr int maxChars = 200000;
  if (text.length() > maxChars) text = text.getLastCharacters(maxChars);
  juce::SystemClipboard::copyTextToClipboard(text);
  return true;
}

juce::String ProcessorBackend::revealLogs() {
  const juce::File logFile = TONE3000Processor::getLogFile();
  if (!logFile.existsAsFile()) return {};
  logFile.revealToUser();
  return logFile.getFullPathName();
}

bool ProcessorBackend::canOpenPresetsFolder() {
#if JUCE_IOS
  return false;
#else
  return true;
#endif
}

bool ProcessorBackend::openPresetsFolder() {
  const juce::File dir = processor_.getUserPresetsDir();
  // A fresh install has no folder until the first save; make it so the
  // user lands somewhere they can drop files into.
  if (!dir.isDirectory() && !dir.createDirectory()) return false;
  // startAsProcess opens the folder itself (Finder / Explorer / xdg-open);
  // revealToUser would select it inside its parent instead.
  return dir.startAsProcess();
}

bool ProcessorBackend::canOpenDateTimeSettings() {
#if JUCE_MAC || JUCE_WINDOWS
  return true;
#else
  // No reliable settings URI across Linux desktops; the UI hides the button.
  return false;
#endif
}

bool ProcessorBackend::openDateTimeSettings() {
#if JUCE_MAC
  // Ventura+ pane id; older systems fall back to the settings root.
  return juce::Process::openDocument(
      "x-apple.systempreferences:com.apple.Date-Time-Settings.extension", {});
#elif JUCE_WINDOWS
  return juce::Process::openDocument("ms-settings:dateandtime", {});
#else
  return false;
#endif
}

bool ProcessorBackend::forwardKeyToHost(HostKey key) {
  if (juce::JUCEApplicationBase::isStandaloneApp()) return false;
  if (auto* peer = peerHost_.getPeer())
    HostKeys::forwardKeyToHost(peer->getNativeHandle(),
                               key == HostKey::enter ? HostKeys::HostKey::enter : HostKeys::HostKey::space);
  return true;
}

}  // namespace t3k::ui
