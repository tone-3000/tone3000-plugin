#include "PluginSettingsPage.h"

#include "InlineChrome.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/TextField.h"
#if JUCE_ANDROID
#include "android/PresetDocuments.h"
#endif

namespace t3k::ui {

namespace {
// External docs: how to measure your rig's calibration levels.
const char* const kCalibrationDocsUrl =
    "https://neural-amp-modeler.readthedocs.io/en/latest/tutorials/calibration.html";

// Oversampling rate choices: the osFactor parameter's choice indices; the
// DSP maps index i to 2^(i+1).
const std::vector<SelectField::Option> kOsFactorOptions = {
    {"0", "2X - Default", {}}, {"1", "4X", {}}, {"2", "8X", {}}};

RichText copy(std::initializer_list<TextRun> runs) { return RichText(runs); }
}  // namespace

// DbuField
// The calibration level: an outlined number field with a bold grey "dBu"
// suffix. Edits are a draft while focused (committing every keystroke would
// reformat the value under the cursor); blur or Enter commits.
class PluginSettingsPage::DbuField : public FormItem {
public:
  static constexpr int kSuffixPad = 52;
  static constexpr float kSuffixPx = 14;

  // `onCommit` runs after a value is written to the parameter.
  DbuField(ParamBinding& param, std::function<void()> onCommit) : param_(param), onCommit_(std::move(onCommit)) {
    field_.setBackground(juce::Colours::transparentBlack);
    field_.setBorder(form::kFieldBorder);
    field_.setCornerRadius(form::kFieldRadius);
    field_.setFontSize(form::kFieldPx);
    field_.setPadding(form::kFieldPadY, form::kFieldPadX, kSuffixPad);
    field_.setPlaceholder("Value");
    field_.setName("Calibration level");
    field_.onEnter = [this] { commit(); };
    field_.onBlur = [this] { commit(); };
    addAndMakeVisible(field_);
    sync();
  }

  // Reflect the parameter unless the user is mid-edit.
  void sync() {
    if (field_.hasFocus()) return;
    field_.setText(juce::String(value(), 1));
  }

  float heightFor(float) const override { return static_cast<float>(form::fieldHeight()); }

  void paint(juce::Graphics& g) override {
    const auto font = Fonts::sans(kSuffixPx, true);
    const float lineH = static_cast<float>(Fonts::normalLineHeight(kSuffixPx));
    const float w = Fonts::width(font, "dBu");
    paint::cssLine(g, "dBu", getWidth() - form::kFieldPadX - w, std::round((getHeight() - lineH) / 2), lineH,
                   w + 2, font, theme::kGray);
  }

  void resized() override { field_.setBounds(getLocalBounds()); }

private:
  float value() const { return param_.normalised() * (kDbuMax - kDbuMin) + kDbuMin; }

  void commit() {
    const auto text = field_.text().trim();
    if (text.isNotEmpty() && text.containsOnly("-+.0123456789")) {
      const float normalised = (text.getFloatValue() - kDbuMin) / (kDbuMax - kDbuMin);
      param_.set(juce::jlimit(0.0f, 1.0f, normalised));
      if (onCommit_) onCommit_();
    }
    field_.setText(juce::String(value(), 1));
  }

  ParamBinding& param_;
  std::function<void()> onCommit_;
  TextField field_;
};

// PluginSettingsPage
PluginSettingsPage::PluginSettingsPage(Services& services)
    : FormStack(form::kSectionGap),
      services_(services),
      infoBar_("Show Info Bar",
               "Shows help text on hover explaining what elements do, plus keyboard shortcuts and a CPU meter."),
      showGate_("Show Gate", "Reduces unwanted noise like hum and hiss while you're playing."),
      showPitch_("Show Pitch Shift",
                 "Transpose your instrument up or down without retuning or use a MIDI expression pedal for "
                 "whammy-style effects."),
      namSize_("NAM A2 Size",
               "Default size for new NAM blocks. Existing blocks keep their own, so presets load as saved."),
      lite_("A2-Lite", "Sounds great and uses less CPU"),
      full_("A2-Full", "Maximum accuracy model"),
      blockSize_("Per-Block NAM Size",
                 copy({TextRun::plain("Adds a "), TextRun::inlineBox(inline_chrome::liteFullChip()),
                       TextRun::plain(" toggle to every NAM block. When off, a block only shows its size if it "
                                      "differs from your default.")})),
      blockSizeTip_(copy({TextRun::plain("Look for "), TextRun::inlineBox(inline_chrome::liteFullChip()),
                          TextRun::plain(" next to each block's power button.")})),
      normalize_("Per-Block Normalization",
                 "Each block has normalization enabled, which levels output for consistent volume across signal "
                 "blocks. Turning this on reveals an optional control that lets you disable normalization per block."),
      normalizeTip_(copy({TextRun::plain("Normalization is now controlled per block. Look for the "),
                          TextRun::inlineBox(inline_chrome::icon(Icon::Equal)),
                          TextRun::plain(" icon on each block, enabled by default.")})),
      calibrateParam_(services.backend, "calibrateInput"),
      dbuParam_(services.backend, "inputCalibrationLevel"),
      osEnabledParam_(services.backend, "osEnabled"),
      osFactorParam_(services.backend, "osFactor"),
      calibration_("Calibration",
                   "Matches your input level to the capture's original recording level, for accurate gain staging."),
      dbu_(std::make_unique<DbuField>(dbuParam_, [this] { rememberMachineDefault(dbuParam_); })),
      calibrationHelp_(copy({TextRun::plain("Set the dBu level that matches your DAW's max digital level. Typical "
                                            "values: +12 dBu (professional gear), +4 dBu (semi-pro). "),
                             TextRun::link("Learn More", kCalibrationDocsUrl, theme::kLinkBlue)})),
      calibrationTip_(copy({TextRun::plain("Captures that include calibration data show a "),
                            TextRun::inlineBox(inline_chrome::icon(Icon::Gauge)),
                            TextRun::plain(juce::String::fromUTF8(
                                " icon on their block and it\xe2\x80\x99s enabled by default."))})),
      calibrationHandoff_("When one calibrated NAM feeds another, output calibration data also sets the handoff "
                          "level between them."),
      oversampling_("Oversampling", "Reduces aliasing. Higher rates improve quality but use more CPU."),
      rateLabel_("Rate", form::kBodyPx, false, theme::kMuted),
      multiCore_("Multi-Core Processing",
                 "Spreads the work across CPU cores for more headroom: stereo chains process in parallel, and "
                 "oversampled NAM models split across cores. Doesn't change the sound."),
      midi_("MIDI Mapping",
            "Control the plugin from pedals and knobs. Mappings are saved with the plugin and work in your DAW too."),
      midiSection_(services),
      presets_("Presets",
               "Export your presets, with their NAM and IR files, to a ZIP file as a backup or to move them to "
               "another device. Import adds the presets in a ZIP, or preset files, to yours."),
      openPresets_("Open presets folder", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      openPresetsBox_(openPresets_, static_cast<float>(openPresets_.preferredHeight())),
      exportPresets_("Export Presets", FormButton::cta()),
      importPresets_("Import Presets", FormButton::cta()),
      exportPresetsBox_(exportPresets_, static_cast<float>(exportPresets_.preferredHeight())),
      importPresetsBox_(importPresets_, static_cast<float>(importPresets_.preferredHeight())),
      diagnostics_("Diagnostics", "Copy recent diagnostic logs to the clipboard and paste them into a bug report."),
      copyLogs_("Copy Logs", FormButton::cta()),
      revealLogs_("Reveal log file on disk", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      copyLogsBox_(copyLogs_, static_cast<float>(copyLogs_.preferredHeight())),
      revealLogsBox_(revealLogs_, static_cast<float>(revealLogs_.preferredHeight())),
      logStatus_(juce::String(), form::kSmallPx),
      account_(services),
      checkAutomatically_("Check for Updates", "Check automatically on open, every hour and when you sign in or out."),
      showUpdateNotices_("Show Update Notices", "Show a pop-up when a new version is available. You can always check here."),
      downloadAutomatically_("Download Automatically", "Get verified Windows installers from GitHub in the background."),
      installAutomatically_("Install on Quit", "Start setup after you quit the app. Close your DAW first. Windows may ask for permission."),
      check_("Check now", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      website_("Open download page", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      checkBox_(check_, static_cast<float>(check_.preferredHeight())),
      websiteBox_(website_, static_cast<float>(website_.preferredHeight())),
      updateStatus_(juce::String(), form::kBodyPx, theme::kMuted),
      update_({}, FormButton::cta()),
      install_("Install and quit", FormButton::cta()),
      updateBox_(update_, static_cast<float>(update_.preferredHeight())),
      installBox_(install_, static_cast<float>(install_.preferredHeight())),
      version_(juce::String(), form::kSmallPx, theme::kSubtle) {
  // Info Bar.
  infoBar_.onChange = [this](bool on) { services_.hints.setEnabled(on); };
  add(display_, infoBar_);

  // Gate / pitch: view settings the faceplate reads from the same keys.
  showGate_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowGateControl, on); };
  showPitch_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowPitchControl, on); };
  add(display_, showGate_);
  add(display_, showPitch_);

  // NAM A2 Size.
  namSize_.setInlineLabel();
  namSize_.content().setGap(form::kControlGap);
  namSize_.content().add(lite_);
  namSize_.content().add(full_);
  lite_.onSelect = [this] { services_.chain.setNamSlimSizeDefault(kSlimSizeLite); };
  full_.onSelect = [this] { services_.chain.setNamSlimSizeDefault(kSlimSizeFull); };
  add(models_, namSize_);

  // Per-block controls.
  blockSize_.content().add(blockSizeTip_);
  blockSize_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowBlockSizeControl, on); };
  add(models_, blockSize_);
  normalize_.content().add(normalizeTip_);
  normalize_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowBlockNormalizeControl, on); };
  add(models_, normalize_);

  // Calibration.
  calibration_.content().add(*dbu_);
  calibration_.content().add(calibrationHelp_);
  calibration_.content().add(calibrationTip_);
  calibration_.content().add(calibrationHandoff_);
  calibrationHelp_.onLink = [](const juce::String& href) { juce::URL(href).launchInDefaultBrowser(); };
  calibration_.onChange = [this](bool on) { setAndRemember(calibrateParam_, on ? 1.0f : 0.0f); };
  add(processing_, calibration_);

  // Oversampling.
  oversampling_.content().setGap(8);
  oversampling_.content().add(rateLabel_);
  oversampling_.content().add(osRate_);
  osRate_.setOptions(kOsFactorOptions);
  osRate_.onChange = [this](const juce::String& v) {
    if (auto* p = services_.backend.parameter("osFactor"))
      setAndRemember(osFactorParam_, p->convertTo0to1(v.getFloatValue()));
  };
  oversampling_.onChange = [this](bool on) { setAndRemember(osEnabledParam_, on ? 1.0f : 0.0f); };
  add(processing_, oversampling_);

  // Multi-core.
  multiCore_.onChange = [this](bool on) { services_.chain.setMultiCore(on); };
  add(processing_, multiCore_);

  // MIDI Mapping.
  midi_.setInlineLabel();
  midi_.content().add(midiSection_);
  a11y::makeGroup(midi_, "MIDI Mapping");
  add(midi_);

  // Native Files/document picker also exposes iCloud Drive on iPad.
  presets_.setInlineLabel();
  presets_.content().setGap(form::kControlGap);
  presets_.content().add(exportPresetsBox_);
  presets_.content().add(importPresetsBox_);
  exportPresets_.onClick = [this] { exportPresets(); };
  importPresets_.onClick = [this] { importPresets(); };
  if (services_.backend.canOpenPresetsFolder()) {
    presets_.content().add(openPresetsBox_);
    openPresets_.onClick = [this] { services_.backend.openPresetsFolder(); };
  }
  a11y::makeGroup(presets_, "Presets");
  add(presets_);

  // Diagnostics.
  diagnostics_.setInlineLabel();
  diagnostics_.content().setGap(form::kControlGap);
  diagnostics_.content().add(copyLogsBox_);
  diagnostics_.content().add(revealLogsBox_);
  diagnostics_.content().add(logStatus_);
  logStatus_.setVisible(false);
  copyLogs_.onClick = [this] {
    showLogStatus(services_.backend.copyLogs() ? "Logs copied to clipboard" : "No log file found yet");
  };
  revealLogs_.onClick = [this] {
    showLogStatus(services_.backend.revealLogs().isNotEmpty() ? "Revealed log file" : "No log file found yet");
  };
  a11y::makeGroup(diagnostics_, "Diagnostics");
  add(diagnostics_);

  // Account: the links to tone3000.com, while signed in.
  account_.addTo(*this);

  // Version / update footer.
  auto& updates = services_.updates;
  if (updates.available()) {
    footer_.add(checkAutomatically_);
    checkAutomatically_.onChange = [&updates](bool on) { updates.setAutomatic(on); };
    showUpdateNotices_.setNested();
    checkAutomatically_.content().add(showUpdateNotices_);
    showUpdateNotices_.onChange = [&updates](bool on) { updates.setShowNotices(on); };
    if (updates.canDownload()) {
      downloadAutomatically_.setNested();
      installAutomatically_.setNested();
      checkAutomatically_.content().add(downloadAutomatically_);
      checkAutomatically_.content().add(installAutomatically_);
      downloadAutomatically_.onChange = [&updates](bool on) { updates.setAutoDownload(on); };
      installAutomatically_.onChange = [&updates](bool on) { updates.setAutoInstall(on); };
    }
    footer_.add(checkBox_, form::kControlGap);
    check_.onClick = [&updates] { updates.checkNow(); };
  }
  footer_.add(updateStatus_, form::kControlGap);
  footer_.add(updateBox_, form::kControlGap);
  footer_.add(installBox_, form::kControlGap);
  footer_.add(websiteBox_, form::kControlGap);
  footer_.add(version_, form::kControlGap);
  update_.onClick = [&updates] { updates.downloadOrCancel(); };
  install_.onClick = [&updates] { updates.install(); };
  website_.onClick = [&updates] {
    if (const auto& u = updates.update()) juce::URL(u->url).launchInDefaultBrowser();
  };
  a11y::makeGroup(footer_, "Updates");
  add(footer_);

  for (auto* p : {&calibrateParam_, &dbuParam_, &osEnabledParam_, &osFactorParam_})
    p->onChange = [this] { syncParams(); };
  services_.prefs.addListener(this);
  services_.chain.addListener(this);
  services_.updates.addListener(this);
  syncPrefs();
  syncParams();
  syncFooter();
  chainChanged(services_.chain.state());
}

PluginSettingsPage::~PluginSettingsPage() {
  services_.updates.removeListener(this);
  services_.chain.removeListener(this);
  services_.prefs.removeListener(this);
}

void PluginSettingsPage::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kShowHints || key == UiPrefs::kShowGateControl || key == UiPrefs::kShowPitchControl ||
      key == UiPrefs::kShowBlockSizeControl || key == UiPrefs::kShowBlockNormalizeControl)
    syncPrefs();
}

void PluginSettingsPage::syncPrefs() {
  infoBar_.setValue(services_.hints.enabled());
  showGate_.setValue(services_.prefs.getBool(UiPrefs::kShowGateControl, true));
  showPitch_.setValue(services_.prefs.getBool(UiPrefs::kShowPitchControl, false));
  const bool size = services_.prefs.getBool(UiPrefs::kShowBlockSizeControl, false);
  blockSize_.setValue(size);
  blockSize_.setExpanded(size);
  const bool normalize = services_.prefs.getBool(UiPrefs::kShowBlockNormalizeControl, false);
  normalize_.setValue(normalize);
  normalize_.setExpanded(normalize);
}

// Calibration and oversampling are host parameters (so a project reopens as
// saved) that also seed new instances machine-wide. Only a user edit here
// updates that default; a host restore or automation moving the same
// parameter does not (see Processor::persistParameterAsMachineDefault).
void PluginSettingsPage::rememberMachineDefault(const ParamBinding& param) {
  services_.backend.persistParamAsMachineDefault(param.id());
}

void PluginSettingsPage::setAndRemember(ParamBinding& param, float normalised) {
  param.set(normalised);
  rememberMachineDefault(param);
}

void PluginSettingsPage::syncParams() {
  const bool calibrate = calibrateParam_.boolValue();
  calibration_.setValue(calibrate);
  calibration_.setExpanded(calibrate);
  dbu_->sync();
  const bool os = osEnabledParam_.boolValue();
  oversampling_.setValue(os);
  oversampling_.setExpanded(os);
  if (auto* p = services_.backend.parameter("osFactor"))
    osRate_.setValue(juce::String(juce::roundToInt(p->convertFrom0to1(osFactorParam_.normalised()))));
}

void PluginSettingsPage::chainChanged(const ChainState& state) {
  const bool full = isSlimSizeFull(state.namSlimSizeDefault);
  lite_.setSelected(!full);
  full_.setSelected(full);
  multiCore_.setValue(state.multiCore);
}

void PluginSettingsPage::setPresetTransferBusy(bool busy) {
  presetTransferBusy_ = busy;
  exportPresets_.setEnabled(!busy);
  importPresets_.setEnabled(!busy);
}

// An AUv3 may not open a window of its own, so JUCE presents the file
// pickers over a parent there (see LocalFiles::pick).
juce::Component* PluginSettingsPage::chooserParent() {
  return juce::SystemStats::isRunningInAppExtensionSandbox() ? getTopLevelComponent() : nullptr;
}

void PluginSettingsPage::exportPresets() {
  if (presetTransferBusy_) return;
  setPresetTransferBusy(true);
  services_.toast.show("Exporting presets...");
  juce::Component::SafePointer<PluginSettingsPage> self(this);
  // Shared ownership holds the source ZIP through compression, the native
  // export picker and its callback, even if Settings/the editor is closed.
  const auto name = "TONE3000-presets-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".zip";
  const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile(name, {});
  const auto temp = std::make_shared<juce::TemporaryFile>(file, file);
  services_.backend.exportPresetBackup(file, [self, temp](juce::Result result) {
    if (self == nullptr) return;
    if (result.failed()) {
      self->setPresetTransferBusy(false);
      self->services_.toast.show(result.getErrorMessage());
      return;
    }
#if JUCE_IOS
    const auto suggested = temp->getFile();  // the picker exports a copy of this file
#else
    const auto suggested = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                               .getChildFile(temp->getFile().getFileName());
#endif
    self->presetChooser_ = std::make_unique<juce::FileChooser>("Export Presets", suggested, "*.zip", true,
                                                               false, self->chooserParent());
    self->presetChooser_->launchAsync(juce::FileBrowserComponent::saveMode |
                                     juce::FileBrowserComponent::canSelectFiles |
                                     juce::FileBrowserComponent::warnAboutOverwriting,
        [self, temp](const juce::FileChooser& chooser) {
          if (self == nullptr) return;
          const auto url = chooser.getURLResult();
          if (!url.isEmpty()) {
#if JUCE_IOS
            // JUCE passes the existing ZIP to Apple's export-as-copy picker;
            // Apple has already copied it to Files/iCloud before this callback.
            self->services_.toast.show("Presets exported");
#elif JUCE_ANDROID
            // A provider URI may have no path or siblings. Keep the ZIP
            // alive until the provider closes its stream on the worker.
            if (juce::Thread::launch([self, temp, url] {
                  const bool saved = exportPresetDocument(temp->getFile(), url);
                  juce::MessageManager::callAsync([self, saved] {
                    if (self == nullptr) return;
                    self->presetChooser_.reset();
                    self->setPresetTransferBusy(false);
                    self->services_.toast.show(saved ? "Presets exported" : "Export failed. Discard the incomplete ZIP.");
                  });
                }))
              return;
            self->services_.toast.show("Export failed. Discard the incomplete ZIP.");
#else
            const auto target = chooser.getResult();
            juce::TemporaryFile output(target);
            const bool saved = temp->getFile().copyFileTo(output.getFile()) && output.overwriteTargetFileWithTemporary();
            self->services_.toast.show(saved ? "Presets exported" : "Could not save the presets");
#endif
          }
          // Never destroy the chooser inside its own callback.
          juce::MessageManager::callAsync([self, temp] {
            if (self != nullptr) {
              self->presetChooser_.reset();
              self->setPresetTransferBusy(false);
            }
          });
        });
  });
}

void PluginSettingsPage::importPresets() {
  if (presetTransferBusy_) return;
  setPresetTransferBusy(true);
  juce::Component::SafePointer<PluginSettingsPage> self(this);
  // Android has no MIME mapping for .t3kpreset. Validate the selected names on import.
#if JUCE_ANDROID
  constexpr auto filter = "*";
#else
  constexpr auto filter = "*.zip;*.t3kpreset";
#endif
  presetChooser_ = std::make_unique<juce::FileChooser>("Import Presets", juce::File{}, filter, true, false,
                                                       chooserParent());
  presetChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                                  juce::FileBrowserComponent::canSelectMultipleItems,
      [self](const juce::FileChooser& chooser) {
        if (self == nullptr) return;
        const auto urls = chooser.getURLResults();
        juce::MessageManager::callAsync([self, urls] {
          if (self == nullptr) return;
          self->presetChooser_.reset();
          if (urls.isEmpty()) {
            self->setPresetTransferBusy(false);
            return;
          }
          self->services_.toast.show("Importing presets...");
          self->services_.backend.importPresets(urls, [self](juce::Result result) {
            if (self == nullptr) return;
            self->setPresetTransferBusy(false);
            self->services_.presets.refresh();
            self->services_.toast.show(result.wasOk() ? "Presets imported" : result.getErrorMessage());
          });
        });
      });
}

// Version / update sit last so diagnostics stay above the footer.
void PluginSettingsPage::updateStatusChanged() {
  syncFooter();
  if (isShowing() && !services_.updates.checking() && services_.updates.status().isNotEmpty())
    help::announce(services_.updates.status());
}

void PluginSettingsPage::syncFooter() {
  const auto& updates = services_.updates;
  const auto& update = updates.update();
  const auto& version = updates.localVersion();
  checkAutomatically_.setValue(updates.automatic());
  checkAutomatically_.setExpanded(updates.automatic());
  showUpdateNotices_.setValue(updates.showNotices());
  downloadAutomatically_.setValue(updates.autoDownload());
  installAutomatically_.setValue(updates.autoInstall());
  if (updates.canDownload()) {
    checkAutomatically_.content().setShown(installAutomatically_, updates.autoDownload());
  }
  check_.setLabel(updates.checking() ? "Checking..." : "Check now");
  auto status = updates.status();
  if (update) {
    update_.setLabel(updates.nativeOffer() ? updates.actionLabel() : "Update to v" + update->version);
    status = "Version " + update->version + " available." + (status.isEmpty() ? juce::String() : " " + status);
  }
  if ((!update && (update_.hasKeyboardFocus(false) || website_.hasKeyboardFocus(false))) ||
      (install_.hasKeyboardFocus(false) && !updates.ready()) ||
      (update_.hasKeyboardFocus(false) && updates.ready())) check_.grabKeyboardFocus();
  updateStatus_.setText(status);
  footer_.setShown(updateStatus_, status.isNotEmpty());
  footer_.setShown(updateBox_, update.has_value() && !updates.ready());
  footer_.setShown(installBox_, updates.ready());
  footer_.setShown(websiteBox_, updates.nativeOffer());
  version_.setText("TONE3000 v" + version);
  footer_.setShown(version_, version.isNotEmpty());
  const bool footer = update.has_value() || version.isNotEmpty();
  setShown(footer_, footer);
  // Every section carries SECTION_GAP below it; only the footer doesn't.
  setTrailing(footer ? 0 : form::kSectionGap);
}

void PluginSettingsPage::showLogStatus(const juce::String& status) {
  logStatus_.setText(status);
  diagnostics_.content().setShown(logStatus_, true);
  logStatusClear_.start(kLogStatusMs, [this] { diagnostics_.content().setShown(logStatus_, false); });
}

}  // namespace t3k::ui
