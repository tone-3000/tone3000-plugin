#include "RecordingButton.h"

#include <chrono>

#include "core/Help.h"
#include "core/Paint.h"

namespace t3k::ui {
namespace {
constexpr int kLengths[] = {15, 30, 60, 120, 180};
constexpr int kPad = 16;
constexpr int kCellWidth = 52;

std::vector<SegmentedText::Cell> lengths() {
  std::vector<SegmentedText::Cell> cells;
  for (int seconds : kLengths)
    cells.emplace_back(juce::String(seconds) + "s", help::Key::recordingWindow);
  return cells;
}

SegmentedText::Style lengthStyle() {
  auto style = SegmentedText::selection();
  style.onBg = theme::kHighlight;
  style.minCellWidth = kCellWidth;
  return style;
}

juce::String clockTime(int seconds) {
  return juce::String(seconds / 60) + ":" + juce::String(seconds % 60).paddedLeft('0', 2);
}
}  // namespace

RecordingButton::Panel::Panel() : window(lengths(), lengthStyle()) {
  setTitle("Retrospective recording");
  addAndMakeVisible(window);
  addAndMakeVisible(arm);
  addAndMakeVisible(save);
  save.setHelpText(help::text(help::Key::recordingSave));
  setSize(380, 222);
}

void RecordingButton::Panel::resized() {
  auto area = contentBounds().reduced(kPad);
  window.setBounds(area.getRight() - window.getWidth(), area.getY() + 34, window.getWidth(), 30);
  auto row = area.removeFromBottom(36);
  arm.setBounds(row.removeFromLeft(150));
  save.setBounds(row.withTrimmedLeft(10));
}

void RecordingButton::Panel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);
  auto area = contentBounds().reduced(kPad);
  paint::text(g, "Retrospective recording", area.removeFromTop(20), Fonts::sans(16, true), theme::kWhite);
  area.removeFromTop(14);
  paint::text(g, "History", area.removeFromTop(30), Fonts::sans(14), theme::kWhite);
  area.removeFromTop(12);
  auto line = area.removeFromTop(18);
  if (duration.isNotEmpty()) {
    g.setColour(theme::kBrandRed);
    g.fillEllipse(line.removeFromLeft(8).withSizeKeepingCentre(8, 8).toFloat());
    line.removeFromLeft(8);
    paint::text(g, duration, line.removeFromRight(112), Fonts::mono(13), theme::kWhite,
                juce::Justification::centredRight);
  }
  paint::text(g, status, line, Fonts::sans(14), theme::kWhite);
  area.removeFromTop(6);
  const auto track = area.removeFromTop(4).toFloat();
  paint::fill(g, track, 2, theme::kSegmentedTrack);
  if (fill > 0) paint::fill(g, track.withWidth(juce::jmax(track.getHeight(), fill * track.getWidth())),
                            2, theme::kBrandYellow);
  area.removeFromTop(9);
  paint::text(g, "Includes DI, processed audio and the current preset.",
              area.removeFromTop(18), Fonts::sans(13), theme::kMuted);
}

RecordingButton::RecordingButton(Services& services)
    : IconButton(Icon::Circle, 28), services_(services) {
  setHelpText(help::text(help::Key::recording));
  onClick = [this] {
    if (panel_.isOpen()) {
      panel_.close();
    } else {
      refresh();
      // A device restart may have cleared the last take since the last tick.
      if (isVisible()) panel_.open(*this, Popover::Align::right, 8);
    }
  };
  panel_.window.onCellClick = [this](int index) {
    seconds_ = kLengths[index];
    refresh();
  };
  panel_.arm.onClick = [this] {
    if (busy_) return;
    if (elapsed_ >= 0 || frozen_) {
      services_.backend.clearRecording();
      frozen_ = {};
      help::announce("Recording cleared.");
    } else {
      const auto result = services_.backend.startRecording(seconds_);
      if (result.failed()) services_.toast.show(result.getErrorMessage());
      else help::announce("Recording started. Keeping the last " + juce::String(seconds_) + " seconds.");
    }
    refresh();
  };
  panel_.save.onClick = [this] { save(); };
  refresh();
  services_.prefs.addListener(this);
  services_.clock.addListener(this);
}

RecordingButton::~RecordingButton() {
  services_.clock.removeListener(this);
  services_.prefs.removeListener(this);
  panel_.close();
}

void RecordingButton::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kShowRecorderControl) syncVisibility();
}

void RecordingButton::syncVisibility() {
  // Showing the button never arms the recorder. Each instance keeps its
  // own active or unsaved take reachable even if another editor hides it.
  const bool show = elapsed_ >= 0 || frozen_ || busy_ ||
                    services_.prefs.getBool(UiPrefs::kShowRecorderControl, false);
  if (show == isVisible()) return;
  // Let the popover distinguish keyboard from pointer use. If focus has
  // left this editor, hide its anchor first to avoid bringing it back.
  if (!show && panel_.hasKeyboardFocus(true)) panel_.close();
  const bool returnFocus = !show && hasKeyboardFocus(true);
  setVisible(show);
  if (!show) panel_.close();
  if (onVisibilityChanged) onVisibilityChanged(returnFocus);
}

void RecordingButton::tick() {
  // Release the native picker after its callback unwinds, without posting
  // a cleanup task that could outlive the plugin.
  if (picked_) {
    const auto url = std::move(*picked_);
    picked_.reset();
    chooser_.reset();
    if (returnFocus_ && isShowing()) grabKeyboardFocus();
    if (url.isEmpty())
      finish("Save cancelled. Take kept until you close the editor.", false);
    else if (archive_)
      finish("Take exported", true);
    else if (!url.isLocalFile())
      finish("Choose a local folder and try again.", false);
    return;
  }
  if (export_.valid() && export_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    try {
      const auto [target, result] = export_.get();
      if (result.failed())
        finish(result.getErrorMessage(), false);
      else if (archive_)
        pick(target);
      else
        finish("Saved " + target.getFileName(), true);
    } catch (const std::exception&) {
      finish("Could not save the take. Check free space and try again.", false);
    }
    return;
  }
  if (elapsed_ < 0 || frozen_) return;
  const auto ms = services_.backend.recordingMilliseconds();
  if (ms < 0) services_.toast.show("Audio restarted. Recording stopped and history cleared.");
  if (ms < 0 || (elapsed_ == 0 && ms > 0) || ms / 1000 != elapsed_ / 1000) refresh();
}

void RecordingButton::refresh() {
  if (!frozen_) elapsed_ = services_.backend.recordingMilliseconds();
  const bool active = elapsed_ >= 0 && !frozen_;
  const bool hasTake = active || frozen_;
  setIcon(active ? Icon::AudioLines : frozen_ ? Icon::Save : Icon::Circle);
  setColour(active ? theme::kBrandRed : frozen_ ? theme::kBrandYellow : theme::kWhite);
  setFillWhenActive(hasTake);
  setTitle(active ? "Retrospective recording on" : frozen_ ? "Unsaved take" : "Retrospective recording");
  for (int i = 0; i < static_cast<int>(std::size(kLengths)); ++i)
    if (seconds_ == kLengths[i]) panel_.window.select(i);
  panel_.window.setEnabled(!hasTake);
  panel_.window.setInteractive(!hasTake);
  panel_.window.setAlpha(hasTake ? theme::kDisabledOpacity : 1.0f);
  panel_.arm.setLabel(active ? "Stop and clear" : frozen_ ? "Discard take" : "Start recording");
  panel_.arm.setHelpText(help::text(hasTake ? help::Key::recordingClear : help::Key::recordingStart));
  panel_.arm.setEnabled(!busy_);
  panel_.save.setLabel(busy_ ? juce::String("Saving") : frozen_ ? juce::String("Retry save")
                              : elapsed_ < seconds_ * 1000 ? juce::String("Save take")
                              : "Save last " + juce::String(seconds_) + " seconds");
  panel_.arm.setName(panel_.arm.getButtonText());
  panel_.save.setName(panel_.save.getButtonText());
  panel_.save.setEnabled(!busy_ && (frozen_ || elapsed_ > 0));
  panel_.save.setLoading(busy_);
  panel_.fill = juce::jlimit(0.0f, 1.0f, static_cast<float>(elapsed_) / (1000.0f * seconds_));
  panel_.status = busy_ ? "Saving take"
                  : frozen_ ? "Take kept until you close the editor."
                  : active ? "Recording in memory"
                           : "Off. History clears when the editor closes.";
  panel_.duration = active ? clockTime(elapsed_ / 1000) + " / " + clockTime(seconds_) : juce::String();
  panel_.setDescription(active ? panel_.status + ", " + juce::String(elapsed_ / 1000) + " of " +
                                     juce::String(seconds_) + " seconds"
                               : panel_.status);
  panel_.resized();  // PillButton re-fits itself when the label changes
  panel_.repaint();
  syncVisibility();
}

void RecordingButton::save() {
  if (busy_) return;
  if (!frozen_) frozen_ = services_.backend.freezeRecording();
  if (!frozen_) {
    finish("No audio to save. Start recording again.", false);
    return;
  }
  busy_ = true;
  panel_.close();
  refresh();
#if JUCE_IOS
  // Files exports a copy of an existing document, so prepare that document
  // first and keep it alive through the callback, even on editor teardown.
  const auto name = "TONE3000-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") +
                    "-" + juce::Uuid().toString().substring(0, 8) + ".zip";
  const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name);
  archive_ = std::make_shared<juce::TemporaryFile>(file, file);
  write(file);
#else
  pick(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
#endif
}

void RecordingButton::pick(const juce::File& suggested) {
  juce::Component::SafePointer<RecordingButton> self(this);
  returnFocus_ = hasKeyboardFocus(false);
  const auto picked = [self](const juce::FileChooser& chooser) {
    if (self == nullptr) return;
    const auto url = chooser.getURLResult();
    self->picked_ = url;
    // A confirmed desktop save must survive closing or hiding the editor
    // before the next UI tick.
    if (!self->archive_ && !url.isEmpty() && url.isLocalFile()) self->write(url.getLocalFile());
  };
#if JUCE_IOS
  auto* parent = juce::SystemStats::isRunningInAppExtensionSandbox() ? getTopLevelComponent() : nullptr;
  auto picker = std::make_shared<juce::FileChooser>("Export take", suggested, "*.zip", true, false, parent);
  const int flags = juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                    juce::FileBrowserComponent::warnAboutOverwriting;
  // iOS retains its native picker during asynchronous file coordination.
  // Keep the JUCE owner and source ZIP until FileChooser::finished takes
  // the callback, even if the host closes the editor before then.
  picker->launchAsync(flags, [picked, picker, archive = archive_](const juce::FileChooser& chooser) {
    juce::ignoreUnused(picker, archive);
    picked(chooser);
  });
#else
  chooser_ = std::make_unique<juce::FileChooser>("Choose a folder for the new take", suggested);
  const int flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
  chooser_->launchAsync(flags, picked);
#endif
}

void RecordingButton::write(const juce::File& destination) {
  services_.toast.show("Saving take...");
  export_ = frozen_(destination, archive_);
  if (!export_.valid()) finish("Could not start saving. Try again.", false);
}

void RecordingButton::finish(const juce::String& message, bool saved) {
  busy_ = false;
  archive_.reset();
  if (saved) frozen_ = {};
  refresh();
  services_.toast.show(message);
}

}  // namespace t3k::ui
