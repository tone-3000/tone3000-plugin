#include "RecordingButton.h"

#include <chrono>
#include <utility>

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

bool RecordingButton::ArmButton::keyPressed(const juce::KeyPress& key) {
  if (key.isKeyCode(juce::KeyPress::returnKey) && std::exchange(held_, true)) return true;
  return PillButton::keyPressed(key);
}

bool RecordingButton::ArmButton::keyStateChanged(bool) {
  if (held_ && !juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::returnKey)) held_ = false;
  return false;
}

void RecordingButton::ArmButton::focusLost(FocusChangeType cause) {
  held_ = false;
  PillButton::focusLost(cause);
}

RecordingButton::Panel::Panel()
    : mode({{"History", "Keep a rolling window of recent playing.", nullptr, 0},
            {"Bars", "Record a fixed number of bars after an optional count-in.", nullptr, 0}}, lengthStyle()),
      window(lengths(), lengthStyle()),
      countIn({{"Off", "Start immediately.", nullptr, 0},
               {"1 bar", "Count in for one bar before recording.", nullptr, 0},
               {"2 bars", "Count in for two bars before recording.", nullptr, 0}}, lengthStyle()),
      click({{"Off", "Hear only the count-in.", nullptr, 0},
             {"On", "Keep the metronome on while recording. Both files stay click-free.", nullptr, 0}},
            lengthStyle()) {
  setTitle("Retrospective recording");
  addAndMakeVisible(mode);
  addAndMakeVisible(window);
  addChildComponent(bars);
  addChildComponent(tempo);
  addChildComponent(meter);
  addChildComponent(countIn);
  addChildComponent(click);
  addChildComponent(folder);
  addChildComponent(forget);
  addAndMakeVisible(arm);
  addAndMakeVisible(save);
  bars.setAccessibleLabel("Bars to record, 1 to 64");
  tempo.setAccessibleLabel("Quarter notes per minute, 20 to 300");
  meter.setAccessibleLabel("Time signature, such as 4/4");
  const Backend::BarTake defaults;
  bars.setText(juce::String(defaults.bars));
  tempo.setText(juce::String(defaults.bpm, 0));
  meter.setText(juce::String(defaults.numerator) + "/" + juce::String(defaults.denominator));
  for (auto* field : {&bars, &tempo, &meter}) {
    field->setFont(Fonts::mono(14));
    field->setJustification(juce::Justification::centred);
  }
  countIn.select(defaults.countIn);
  click.select(defaults.click ? 1 : 0);
  countIn.onCellClick = [this](int i) { countIn.select(i); };
  click.onCellClick = [this](int i) { click.select(i); };
  folder.setHelpText("Auto-save each complete take in a new folder until you close the editor.");
  forget.setHelpText("Turn off auto-save. Completed takes stay in memory until you save or close the editor.");
  save.setHelpText(help::text(help::Key::recordingSave));
  setBars(false);
}

void RecordingButton::Panel::setBars(bool enabled) {
  timed = enabled;
  mode.select(timed ? 1 : 0);
  window.setVisible(!timed);
  for (auto* field : {&bars, &tempo, &meter}) field->setVisible(timed);
  countIn.setVisible(timed);
  click.setVisible(timed);
#if JUCE_IOS
  folder.setVisible(timed && !juce::SystemStats::isRunningInAppExtensionSandbox());
#else
  folder.setVisible(timed);
#endif
  forget.setVisible(timed && destination.isNotEmpty());
  setSize(380, timed ? 390 : 226);
  if (isOpen()) reposition();
}

void RecordingButton::Panel::setEditing(bool enabled) {
  for (auto* group : {&mode, &window, &countIn, &click}) {
    group->setInteractive(enabled);
    group->setEnabled(enabled);
    // The selected cell still tells the player which click and count-in
    // are running. Keep it legible while the control is locked.
    group->setAlpha(enabled ? 1.0f : theme::kMuted.getFloatAlpha());
  }
  for (auto* field : {&bars, &tempo, &meter}) {
    field->setEnabled(enabled);
    field->setAlpha(enabled ? 1.0f : theme::kDisabledOpacity);
  }
  folder.setEnabled(enabled);
  forget.setEnabled(enabled);
}

juce::Result RecordingButton::Panel::readPlan(Backend::BarTake& plan) const {
  const auto number = bars.text().trim();
  const auto bpm = tempo.text().trim().replaceCharacter(',', '.');
  const auto signature = meter.text().trim();
  const auto top = signature.upToFirstOccurrenceOf("/", false, false);
  const auto bottom = signature.fromFirstOccurrenceOf("/", false, false);
  const auto digits = [](const juce::String& s) {
    return s.isNotEmpty() && s.length() <= 2 && s.containsOnly("0123456789");
  };
  if (!digits(number) || number.getIntValue() < 1 || number.getIntValue() > 64)
    return juce::Result::fail("Enter 1 to 64 bars.");
  if (bpm.length() > 6 || !bpm.containsOnly("0123456789.") || bpm.indexOf(".") != bpm.lastIndexOf(".") ||
      bpm.endsWithChar('.') || bpm.getDoubleValue() < 20 || bpm.getDoubleValue() > 300)
    return juce::Result::fail("Enter a tempo from 20 to 300 BPM.");
  if (!digits(top) || top.getIntValue() < 1 || top.getIntValue() > 12 || (bottom != "4" && bottom != "8"))
    return juce::Result::fail("Use 1 to 12 beats over 4 or 8, such as 3/4 or 6/8.");
  plan = {number.getIntValue(), bpm.getDoubleValue(), top.getIntValue(), bottom.getIntValue(),
          countIn.isOn(0) ? 0 : countIn.isOn(1) ? 1 : 2, click.isOn(1)};
  return juce::Result::ok();
}

void RecordingButton::Panel::resized() {
  auto area = contentBounds().reduced(kPad);
  const int y = area.getY();
  const auto right = [&](juce::Component& c, int offset) {
    c.setBounds(area.getRight() - c.getWidth(), y + offset, c.getWidth(), 30);
  };
  right(mode, 0);
  right(window, 42);
  auto rowFields = area.withY(y + 64).withHeight(34);
  bars.setBounds(rowFields.removeFromLeft(100));
  rowFields.removeFromLeft(10);
  tempo.setBounds(rowFields.removeFromLeft(116));
  meter.setBounds(rowFields.withTrimmedLeft(10));
  right(countIn, 110);
  right(click, 150);
  right(folder, 190);
  if (forget.isVisible()) forget.setBounds(folder.getX() - forget.getWidth() - 6, y + 190, forget.getWidth(), 30);
  auto row = area.removeFromBottom(36);
  arm.setBounds(row.removeFromLeft(150));
  save.setBounds(row.withTrimmedLeft(10));
}

void RecordingButton::Panel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);
  auto area = contentBounds().reduced(kPad);
  paint::text(g, "Recorder", area.removeFromTop(30), Fonts::sans(16, true), theme::kWhite);
  area.removeFromTop(12);
  const auto label = [&](const juce::String& name) {
    paint::text(g, name, area.removeFromTop(30), Fonts::sans(14), theme::kWhite);
  };
  if (timed) {
    for (auto* field : {&bars, &tempo, &meter})
      paint::text(g, field == &bars ? "Bars" : field == &tempo ? "BPM" : "Meter",
                  field->getBounds().translated(0, -22).withHeight(18), Fonts::sans(13), theme::kMuted,
                  juce::Justification::centred);
    area.removeFromTop(68);
    label("Count-in");
    area.removeFromTop(10);
    label("Click while playing");
    area.removeFromTop(10);
    auto line = area.removeFromTop(30);
    if (folder.isVisible()) line.setRight((forget.isVisible() ? forget : folder).getX() - 8);
    paint::text(g, !folder.isVisible() ? "Keep in memory, then export to Files"
                    : destination.isEmpty() ? "Auto-save off" : "To " + destination, line, Fonts::sans(14), theme::kWhite);
  } else {
    label("History");
  }
  area = area.withTop(arm.getY() - 68);
  auto line = area.removeFromTop(18);
  if (duration.isNotEmpty()) {
    g.setColour(theme::kBrandRed);
    g.fillEllipse(line.removeFromLeft(8).withSizeKeepingCentre(8, 8).toFloat());
    line.removeFromLeft(8);
    paint::text(g, duration, line.removeFromRight(timed ? 160 : 112), Fonts::mono(13), theme::kWhite,
                juce::Justification::centredRight);
  }
  paint::text(g, status, line, Fonts::sans(14), theme::kWhite);
  area.removeFromTop(6);
  const auto track = area.removeFromTop(4).toFloat();
  paint::fill(g, track, 2, theme::kSegmentedTrack);
  if (fill > 0) paint::fill(g, track.withWidth(juce::jmax(track.getHeight(), fill * track.getWidth())),
                            2, theme::kBrandYellow);
  area.removeFromTop(9);
  const auto hint = timed ? "Click goes to the output, never to the saved WAVs."
                          : "Includes DI, processed audio and the current preset.";
  paint::text(g, notice.isEmpty() ? juce::String(hint) : notice, area.removeFromTop(18), Fonts::sans(13),
              notice.isEmpty() ? theme::kMuted : theme::kBrandYellow);
}

RecordingButton::RecordingButton(Services& services)
    : IconButton(Icon::AudioLines, 28), services_(services) {
  setHelpText(help::text(help::Key::recording));
  onClick = [this] {
    if (panel_.isOpen()) {
      panel_.dismiss();
    } else {
      refresh();
      // A device restart may have cleared the last take since the last tick.
      if (isVisible()) panel_.open(*this, Popover::Align::right, 8);
    }
  };
  panel_.mode.onCellClick = [this](int index) {
    panel_.notice.clear();
    panel_.setBars(index == 1);
    refresh();
  };
  panel_.window.onCellClick = [this](int index) {
    seconds_ = kLengths[index];
    refresh();
  };
  panel_.onDismiss = [this] {
    confirmClear_ = false;
    panel_.notice.clear();
  };
  for (auto* field : {&panel_.bars, &panel_.tempo, &panel_.meter})
    field->onChange = [this](const juce::String&) {
      if (panel_.notice.isEmpty()) return;
      panel_.notice.clear();
      refresh();
    };
  panel_.folder.onClick = [this] {
    if (busy_ || frozen_ || elapsed_ >= 0) return;
#if JUCE_IOS
    // The standalone app exposes its Documents folder in Files. An
    // extension's private container is not a user-visible destination.
    destination_ = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    refresh();
#else
    choosingFolder_ = true;
    busy_ = true;
    panel_.close();
    pick(destination_ == juce::File{} ? juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                                      : destination_);
#endif
  };
  panel_.forget.onClick = [this] {
    destination_ = juce::File{};
    refresh();
  };
  panel_.arm.onClick = [this] {
    if (busy_) return;
    if (elapsed_ >= 0 || frozen_) {
      if (!confirmClear_) {
        confirmClear_ = true;
        help::announce("Press Confirm discard to delete this take.");
        refresh();
        return;
      }
      confirmClear_ = false;
      stopTimer();
      services_.backend.clearRecording();
      frozen_ = {};
      panel_.notice.clear();
      help::announce("Recording cleared.");
      refresh();
    } else {
      start();
    }
  };
  panel_.save.onClick = [this] { save(); };
  juce::Component::SafePointer<RecordingButton> self(this);
  services_.backend.onRecorderStart = [self] {
    if (self != nullptr && self->isShowing()) self->start();
  };
  // A pedal can fire over Settings, a dialog or a DAW that owns focus.
  // Protect the audio immediately without opening a chooser or moving focus.
  services_.backend.onRecorderSave = [self] {
    if (self == nullptr || !self->isShowing()) return;
    if (self->takePending()) return;
    if (self->services_.backend.recordingMilliseconds() <= 0) {
      self->report("No audio to keep yet.");
      return;
    }
    if (self->panel_.timed && self->services_.backend.barPosition().complete) {
      self->completeTake();
    } else if (self->freeze()) self->showKeptTake();
  };
  refresh();
  services_.prefs.addListener(this);
  services_.clock.addListener(this);
}

RecordingButton::~RecordingButton() {
  stopTimer();
  // The host may close the editor after the final sample but before our
  // next message-thread tick. Honour a previously chosen destination.
  if (panel_.timed && destination_ != juce::File{} && services_.backend.barPosition().complete)
    if (auto take = services_.backend.freezeRecording()) take(destination_, {});
  services_.backend.onRecorderStart = nullptr;
  services_.backend.onRecorderSave = nullptr;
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
#if !JUCE_IOS
  // Release the native picker after its callback unwinds, without posting
  // a cleanup task that could outlive the plugin.
  if (picked_) {
    const auto url = std::move(*picked_);
    picked_.reset();
    chooser_.reset();
    if (returnFocus_ && isShowing()) grabKeyboardFocus();
    if (choosingFolder_) {
      choosingFolder_ = false;
      busy_ = false;
      if (!url.isEmpty() && url.isLocalFile()) destination_ = url.getLocalFile();
      refresh();
      if (isShowing()) panel_.open(*this, Popover::Align::right, 8);
      if (!url.isEmpty() && !url.isLocalFile()) report("Choose a local folder for automatic saving.");
      return;
    }
    if (url.isEmpty())
      finish("Save cancelled. Take kept until you close the editor.", false);
    else if (!url.isLocalFile())
      finish("Choose a local folder and try again.", false);
    return;
  }
#endif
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
  if (elapsed_ < 0 || frozen_ || panel_.timed) return;
  const auto ms = services_.backend.recordingMilliseconds();
  if (elapsed_ == 0 && ms > 0) panel_.notice.clear();
  if (ms < 0) report("Audio restarted. Recording history cleared.");
  if (ms < 0 || (elapsed_ == 0 && ms > 0) || ms / 1000 != elapsed_ / 1000) refresh();
}

// Unlike the UI clock, this timer still runs when the DAW hides the
// editor. Only the audio thread decides which samples belong to the take.
void RecordingButton::timerCallback() {
  const auto pos = services_.backend.barPosition();
  const auto ms = services_.backend.recordingMilliseconds();
  if (elapsed_ == 0 && ms > 0) panel_.notice.clear();
  if (ms >= 0 && pos.interrupted && !position_.interrupted)
    report("Audio paused. Check the timing of this take.");
  if (ms < 0) {
    stopTimer();
    report("Audio restarted. Unfinished take discarded.");
    refresh();
  } else if (pos.complete) {
    completeTake();
  } else if (pos != position_ || (ms > 0 && elapsed_ == 0)) {
    if (ms < elapsed_ || pos.countInBeats > position_.countInBeats)
      report("Channel count changed. Restarting the take.");
    refresh();
  }
}

void RecordingButton::report(const juce::String& message) {
  if (!panel_.isOpen()) return services_.toast.show(message);
  panel_.notice = message;
  refresh();
  help::announce(message);
}

void RecordingButton::showKeptTake() {
  refresh();
  // The open panel already shows this status and would cover the toast.
  if (!panel_.isOpen()) services_.toast.show("Take kept. Open Recorder to save before closing the editor.");
}

void RecordingButton::completeTake() {
  if (!freeze()) return;
  if (destination_ == juce::File{}) return showKeptTake();
  busy_ = true;
  retry_ = true;
  // Match a manual save. The open panel covers the export result toast.
  panel_.close();
  refresh();
  write(destination_);
}

void RecordingButton::paintButton(juce::Graphics& g, bool hover, bool down) {
  if (panel_.timed && !frozen_ && elapsed_ >= 0 && (position_.countInBeats || position_.bar)) {
    const bool counting = position_.countInBeats > 0;
    paint::text(g, juce::String(counting ? position_.countInBeats : position_.bar), getLocalBounds(),
                Fonts::mono(15, true), counting ? theme::kBrandYellow : theme::kBrandRed, juce::Justification::centred);
    return;
  }
  IconButton::paintButton(g, hover, down);
}

void RecordingButton::refresh() {
  if (!frozen_) elapsed_ = services_.backend.recordingMilliseconds();
  const bool active = elapsed_ >= 0 && !frozen_;
  const bool hasTake = active || frozen_;
  setIcon(frozen_ ? Icon::Save : Icon::AudioLines);
  setColour(active ? theme::kBrandRed : frozen_ ? theme::kBrandYellow : theme::kWhite);
  setFillWhenActive(hasTake);
  setTitle(active ? "Retrospective recording on" : frozen_ ? "Unsaved take" : "Retrospective recording");
  for (int i = 0; i < static_cast<int>(std::size(kLengths)); ++i)
    if (seconds_ == kLengths[i]) panel_.window.select(i);
  panel_.setEditing(!hasTake && !busy_);
  panel_.destination = destination_.getFileName();
  panel_.forget.setVisible(panel_.timed && panel_.destination.isNotEmpty());
#if JUCE_IOS
  panel_.folder.setLabel("Save to Files");
  panel_.folder.setEnabled(!hasTake && !busy_ && panel_.destination.isEmpty());
#else
  panel_.folder.setLabel(panel_.destination.isEmpty() ? "Choose folder" : "Change");
#endif
  if (!hasTake) confirmClear_ = false;
  panel_.arm.setLabel(confirmClear_ ? "Confirm discard" : active ? "Stop and clear" : frozen_ ? "Discard take"
                                                                       : "Start recording");
  panel_.arm.setHelpText(help::text(hasTake ? help::Key::recordingClear : help::Key::recordingStart));
  panel_.arm.setEnabled(!busy_);
  panel_.save.setLabel(busy_ ? juce::String("Saving") : frozen_ ? juce::String(retry_ ? "Retry save" : "Save take")
                              : panel_.timed || elapsed_ < seconds_ * 1000 ? juce::String("Save take")
                              : "Save last " + juce::String(seconds_) + " seconds");
  panel_.arm.setName(panel_.arm.getButtonText());
  panel_.save.setName(panel_.save.getButtonText());
  panel_.save.setEnabled(!busy_ && (frozen_ || elapsed_ > 0));
  panel_.save.setLoading(busy_);
  const double durationMs = panel_.timed && hasTake
      ? plan_.bars * plan_.numerator * 240000.0 / (plan_.denominator * plan_.bpm)
      : seconds_ * 1000.0;
  panel_.fill = static_cast<float>(std::clamp(elapsed_ / durationMs, 0.0, 1.0));
  panel_.status = busy_ ? "Saving take"
                  : frozen_ ? "Take kept until you close the editor."
                  : active ? "Recording in memory"
                           : "Off. History clears when the editor closes.";
  panel_.duration = active ? clockTime(elapsed_ / 1000) + " / " + clockTime(seconds_) : juce::String();
  if (panel_.timed && active) {
    position_ = services_.backend.barPosition();
    const bool counting = position_.countInBeats > 0;
    panel_.status = position_.interrupted ? "Check timing" : counting ? "Count-in" : "Recording";
    panel_.duration = counting ? juce::String(position_.countInBeats) +
                                     (position_.countInBeats == 1 ? " beat left" : " beats left")
                               : "Bar " + juce::String(position_.bar) + "/" + juce::String(plan_.bars) +
                                     "  Beat " + juce::String(position_.beat);
    setTitle(panel_.status + " " + panel_.duration);
  } else if (panel_.timed && frozen_ && position_.interrupted && !busy_) {
    panel_.status = "Check timing. Save before closing.";
  } else if (panel_.timed && !hasTake) {
    panel_.status = destination_ == juce::File{} ? "Stops after the last bar. Save manually."
                                                : "Saves automatically after the last bar.";
  }
  panel_.setDescription(active && !panel_.timed
      ? panel_.status + ", " + juce::String(elapsed_ / 1000) + " of " + juce::String(seconds_) + " seconds"
      : (panel_.status + " " + panel_.duration).trim());
  if (panel_.notice.isNotEmpty()) panel_.setDescription(panel_.getDescription() + ". " + panel_.notice);
  panel_.resized();  // PillButton re-fits itself when the label changes
  panel_.repaint();
  syncVisibility();
}

bool RecordingButton::takePending() {
  if (!busy_ && !frozen_) return false;
  if (busy_) services_.toast.show(choosingFolder_ ? "Choose a destination first." : "Saving take...");
  else if (!panel_.isOpen()) services_.toast.show("Take kept. Open Recorder to save or discard it.");
  return true;
}

bool RecordingButton::start() {
  if (!isVisible() || !isEnabled()) return false;
  if (takePending()) return true;
  if (services_.backend.recordingMilliseconds() >= 0) return true;
  if (!services_.prefs.getBool(UiPrefs::kShowRecorderControl, false)) return false;
  panel_.notice.clear();
  auto result = panel_.timed ? panel_.readPlan(plan_) : services_.backend.startRecording(seconds_);
  if (panel_.timed && result.wasOk()) result = services_.backend.startBarRecording(plan_);
  if (result.failed()) report(result.getErrorMessage());
  else if (panel_.timed) {
    startTimerHz(30);
    help::announce(plan_.countIn ? "Counting in." : "Recording started.");
  }
  else help::announce("Recording started. Keeping the last " + juce::String(seconds_) + " seconds.");
  refresh();
  return true;
}

bool RecordingButton::freeze() {
  stopTimer();
  panel_.notice.clear();
  confirmClear_ = false;
  // The last UI tick can be a whole beat behind the finished take.
  elapsed_ = services_.backend.recordingMilliseconds();
  if (panel_.timed) position_ = services_.backend.barPosition();
  frozen_ = services_.backend.freezeRecording();
  if (!frozen_) {
    finish("No audio to save. Start recording again.", false);
    return false;
  }
  retry_ = false;
  return true;
}

bool RecordingButton::save() {
  if (!isShowing() || !isEnabled()) return false;
  if (busy_) return takePending();
  if (!frozen_) {
    // Audio may have arrived (or restarted) since the last UI tick.
    const auto ms = services_.backend.recordingMilliseconds();
    if (ms < 0) return false;
    if (ms == 0) {
      report("No audio to save yet.");
      return true;
    }
    if (!freeze()) return true;  // already reported the failed save
  }
  retry_ = true;
  busy_ = true;
  panel_.close();
  refresh();
#if JUCE_IOS
  // The share sheet exports an existing document. Hold it until the
  // system reports completion or this editor dismisses the sheet.
  const auto name = "TONE3000-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") +
                    "-" + juce::Uuid().toString().substring(0, 8) + ".zip";
  const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name);
  archive_ = std::make_shared<juce::TemporaryFile>(file, file);
  write(file);
#else
  pick(panel_.timed && destination_.isDirectory() ? destination_
      : juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
#endif
  return true;
}

void RecordingButton::pick(const juce::File& suggested) {
  juce::Component::SafePointer<RecordingButton> self(this);
  returnFocus_ = hasKeyboardFocus(false);
#if JUCE_IOS
  // A FileChooser captured by its own callback would keep itself and the
  // ZIP alive if a file provider failed to complete coordination.
  auto* parent = juce::SystemStats::isRunningInAppExtensionSandbox() ? getTopLevelComponent() : nullptr;
  share_ = juce::ContentSharer::shareFilesScoped(
      {juce::URL(suggested)},
      [self](bool completed, const juce::String& error) {
        if (self == nullptr) return;
        if (self->returnFocus_ && self->isShowing()) self->grabKeyboardFocus();
        if (completed) self->finish("Take exported", true);
        else self->finish(error.isEmpty() ? "Save cancelled. Take kept until you close the editor."
                                         : "Export not confirmed. Check Files before retrying.", false);
      },
      parent);
#else
  const auto picked = [self](const juce::FileChooser& chooser) {
    if (self == nullptr) return;
    const auto url = chooser.getURLResult();
    self->picked_ = url;
    // A confirmed desktop save must survive closing or hiding the editor
    // before the next UI tick.
    if (!self->choosingFolder_ && !url.isEmpty() && url.isLocalFile()) self->write(url.getLocalFile());
  };
  const auto title = choosingFolder_ ? "Choose an auto-save folder" : "Choose a folder for the new take";
  chooser_ = std::make_unique<juce::FileChooser>(title, suggested);
  const int mode = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
  chooser_->launchAsync(mode, picked);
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
  report(message);
}

}  // namespace t3k::ui
