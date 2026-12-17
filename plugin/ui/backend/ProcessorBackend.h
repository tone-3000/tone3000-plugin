// ui::Backend over the real TONE3000Processor. Owns the standalone
// audio-settings controller (nullptr in hosts) and forwards its
// device-change pushes and the MIDI mapper's change hook to Backend
// listeners.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "Backend.h"
#include "Processor.h"
#include "StandaloneAudioSettings.h"

namespace t3k::ui {

// The per-machine preferences file. Every plugin instance in the process
// reads and writes the same file, and PropertiesFile saves its whole
// in-memory copy, so two instances each holding their own would clobber
// each other's writes: one shared instance per process. Across processes
// (each DAW, the standalone) UiPrefs merges under the lock and saves each
// write itself, so the file never autosaves.
struct PrefsFile {
  juce::InterProcessLock lock{"TONE3000.ui-preferences"};
  juce::PropertiesFile file{[this] {
    auto options = TONE3000Processor::uiPreferencesOptions();
    options.processLock = &lock;
    options.millisecondsBeforeSaving = -1;
    return options;
  }()};
};

class ProcessorBackend : public Backend {
public:
  // `peerHost` is the editor: its window peer handle is what host-key
  // forwarding needs.
  ProcessorBackend(TONE3000Processor& processor, juce::Component& peerHost);
  ~ProcessorBackend() override;

  juce::RangedAudioParameter* parameter(const juce::String& id) override;

  juce::var getChainState(int knownRevision) override;
  juce::uint32 chainRevision() override;
  bool undoChain() override;
  bool redoChain() override;
  bool resetToDefault() override;

  std::string loadTone(const juce::String& toneJson, const std::string& targetInsertId) override;
  juce::var loadLocalTonePath(const juce::File& source, const std::string& targetInsertId) override;
  juce::var loadLocalToneUrls(const juce::Array<juce::URL>& sources,
                              const std::string& targetInsertId) override;
  bool swapTone(const std::string& blockId, const juce::String& toneJson) override;
  bool beginAudition(const juce::String& toneJson, const std::string& targetId) override;
  bool commitAudition() override;
  bool cancelAudition() override;
  bool refreshToneMetadata(const juce::String& toneJson) override;
  bool switchModel(const std::string& blockId, int modelId, const juce::var& model) override;
  bool retryModelLoad(const std::string& blockId) override;
  bool removeChainBlock(const std::string& blockId) override;
  bool reorderChainBlocks(const std::vector<std::string>& newOrder) override;
  bool moveBlockToChain(const std::string& blockId, const juce::String& side, int index) override;
  std::string duplicateChainBlock(const std::string& blockId, const juce::String& side,
                                  int index) override;
  bool copyChainBlock(const std::string& blockId) override;
  std::string pasteChainBlock(const juce::String& side, int index) override;
  bool swapChains() override;
  bool setChainBranch(const juce::String& side, const std::string& afterBlockId) override;
  bool clearChainBranch() override;
  bool setChainMerge(const juce::String& side, const std::string& afterBlockId) override;
  bool clearChainMerge() override;
  void setStereoMode(bool enabled) override;
  void setInputMode(const juce::String& mode) override;
  void setSpreadPre(bool pre) override;
  void setActiveEditChain(const juce::String& side) override;
  void setNamSlimSizeDefault(double slimSize) override;
  void setMultiCore(bool enabled) override;
  void persistParamAsMachineDefault(const juce::String& id) override;

  bool setBlockParam(const std::string& blockId, const juce::String& param, double value) override;
  bool setBlockSlimSize(const std::string& blockId, double slimSize) override;
  bool setBlockIrStereo(const std::string& blockId, bool stereo) override;
  bool setBlockEqBand(const std::string& blockId, int bandIndex, const juce::var& band) override;
  bool setBlockEqEnabled(const std::string& blockId, bool enabled) override;
  bool setBlockEqPre(const std::string& blockId, bool pre) override;
  bool resetBlockEq(const std::string& blockId) override;
  bool setBlockSpectrumEnabled(const std::string& blockId, bool enabled) override;
  juce::var getBlockSpectrum(const std::string& blockId) override;

  juce::var getPresetList() override;
  juce::var savePreset(const juce::String& name) override;
  bool loadPreset(const juce::String& presetId) override;
  bool renamePreset(const juce::String& presetId, const juce::String& newName) override;
  bool deletePreset(const juce::String& presetId) override;
  bool movePreset(const juce::String& presetId, int delta) override;

  void exportPresetBackup(const juce::File& file, PresetExportDone done) override;
  void importPresets(const juce::Array<juce::URL>& urls, PresetTransferDone done) override;

  juce::var getAudioDeviceState() override;
  juce::var setAudioDeviceType(const juce::String& typeName) override;
  juce::var setAudioDevice(const juce::String& kind, const juce::String& name) override;
  juce::var setAudioInputChannels(const juce::Array<juce::var>& indices) override;
  juce::var setAudioOutputPair(int pairIndex) override;
  juce::var setAudioSampleRate(double rate) override;
  juce::var setAudioBufferSize(int samples) override;
  juce::var setHearYourself(bool hear) override;
  juce::var playTestTone() override;
  juce::var openAudioControlPanel() override;
  juce::var restartAudioDevice() override;
  juce::var openMicSettings() override;
  juce::var setMidiInputEnabled(const juce::String& id, bool enabled) override;
  juce::var openBluetoothMidiPairing() override;
  void setAudioInputMetering(bool enabled) override;
  juce::var getAudioInputLevels() override;

  juce::var getMidiMapState() override;
  void setMidiChannelFilter(int channel) override;
  void startMidiLearn(const juce::String& targetId) override;
  void cancelMidiLearn() override;
  bool removeMidiMapping(const juce::String& targetId) override;
  bool setMidiCcMapping(const juce::String& targetId, int cc) override;

  juce::var getMeterLevels() override;
  void setTunerEnabled(bool enabled) override;
  void setTunerMuted(bool muted) override;
  juce::var getTunerReading() override;
  void startAutoBalance() override;
  void cancelAutoBalance() override;
  juce::var pollAutoBalance() override;
  void startAutoOffset() override;
  void cancelAutoOffset() override;
  juce::var pollAutoOffset() override;

  juce::String pluginVersion() override;
  juce::String uniqueDeviceId() override;
  void setAccessToken(const juce::String& token) override;
  void copyToClipboard(const juce::String& text) override;
  bool copyLogs() override;
  juce::String revealLogs() override;
  bool canOpenPresetsFolder() override;
  bool openPresetsFolder() override;
  bool canOpenDateTimeSettings() override;
  bool openDateTimeSettings() override;
  bool forwardKeyToHost(HostKey key) override;

private:
  // Standalone-only calls resolve to void in hosts.
  template <typename Fn>
  juce::var withAudioSettings(Fn&& fn) {
    return audioSettings_ != nullptr ? fn(*audioSettings_) : juce::var();
  }

  TONE3000Processor& processor_;
  juce::Component& peerHost_;
  std::unique_ptr<StandaloneAudioSettings> audioSettings_;
  juce::ThreadPool& transfers();
  std::unique_ptr<juce::ThreadPool> transfers_;
  JUCE_DECLARE_WEAK_REFERENCEABLE(ProcessorBackend)
};

}  // namespace t3k::ui
