#include "LiveView.h"

#include <utility>

#include "core/Brand.h"
#include "core/Design.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "services/CueTimes.h"
#include "widgets/DotMeter.h"
#include "widgets/form/FormStyle.h"

namespace t3k::ui {
namespace {
constexpr int kMargin = 24, kMonitorHeight = 80;
constexpr int kFormInset = 20, kLabelWidth = 88;

juce::String position(int index) {
  return juce::String(index + 1).paddedLeft('0', 2);
}

void label(PillButton& button, const juce::String& text) {
  if (button.getButtonText() == text) return;
  button.setName(text);
  button.setLabel(text);
}
}  // namespace

LiveView::LiveView(Services& services)
    : services_(services), set_(services.backend, services.chain, services.presets, services.prefs) {
  setOpaque(true);
  setMouseClickGrabsKeyboardFocus(false);
  a11y::makeGroup(*this, "Live mode");
  for (auto* b : {&edit_, &exit_, &previous_, &next_, &tuner_, &clear_}) addAndMakeVisible(b);
  for (auto* b : {&previous_, &next_, &tuner_}) b->setMetrics({24, 14, 24, 12});
  edit_.setLeadingIcon(Icon::Pencil, 16);
  exit_.setLeadingIcon(Icon::X, 16);
  previous_.setLeadingIcon(Icon::ChevronLeft, 24);
  next_.setLeadingIcon(Icon::ChevronRight, 24);
  add_.setLeadingIcon(Icon::Plus, 16);
  up_.setLeadingIcon(Icon::ChevronUp, 16);
  down_.setLeadingIcon(Icon::ChevronDown, 16);
  erase_.setLeadingIcon(Icon::Trash2, 16);
  addChildComponent(editor_);
  for (auto* b : {&create_, &erase_, &add_, &remove_, &up_, &down_, &play_, &check_}) editor_.addAndMakeVisible(b);
  for (auto* select : {&lists_, &presets_, &slots_, &programs_}) editor_.addAndMakeVisible(select);
  editor_.addAndMakeVisible(name_);
  editor_.addAndMakeVisible(time_);
  for (auto* b : {&setTime_, &clearTime_, &midi_}) editor_.addAndMakeVisible(b);
  addChildComponent(follow_);
  time_.setPlaceholder("mm:ss.sss");
  time_.setAccessibleLabel("Optional cue time from song start in minutes and seconds");
  time_.setFont(Fonts::mono(form::kFieldPx));
  time_.setCornerRadius(form::kFieldRadius);
  time_.setBackground(theme::kBlack);
  time_.setBorder(form::kFieldBorder);
  time_.onEscape = [this] { finishEditing(); };
  time_.onEnter = setTime_.onClick = [this] {
    confirmDelete(false);
    const auto ms = cueTimes::parse(time_.text());
    if (!ms || *ms < 0) return message("Enter a time like 01:24 or 01:24.500.");
    const auto result = set_.setTime(slot_, *ms);
    if (result.failed()) return message(result.getErrorMessage());
    message(services_.backend.liveUsesHostClock() ? "Press Done, then Follow DAW."
                                                  : "Press Done, then Start cues.", false);
  };
  clearTime_.onClick = [this] {
    confirmDelete(false);
    feedback_.clear();
    const auto result = set_.setTime(slot_, cueTimes::manual);
    if (result.failed()) message(result.getErrorMessage());
  };
  follow_.onClick = [this] { set_.setArmed(!set_.armed()); };
  midi_.setLeadingIcon(Icon::Download, 16);
  midi_.setDescription(services_.backend.receivesMidiPrograms()
      ? "Export channel 1 Program Changes. On the receiver select PC uses setlist."
      : "Export for another MIDI player. Use Follow DAW here. VST3 programs select library presets.");
  midi_.onClick = [this] { exportTrack(); };
  name_.setAccessibleLabel("New setlist name");
  name_.setPlaceholder("New setlist name");
  name_.setFontSize(form::kFieldPx);
  name_.setCornerRadius(form::kFieldRadius);
  name_.setBackground(theme::kBlack);
  name_.setBorder(form::kFieldBorder);
  presets_.setPlaceholder("No saved presets");
  slots_.setPlaceholder("No entries");
  if (services_.backend.receivesMidiPrograms()) {
    programs_.setOptions({{"library", "PC uses library", "Preset number"},
                          {"setlist", "PC uses setlist", "0 = first position"}});
  } else {
    programs_.setOptions({{"library", "VST3 uses library", {}}});
    programs_.setDescription("Map Next and Previous to step through the setlist in VST3.");
  }
  programs_.onChange = [this](const juce::String& value) {
    confirmDelete(false);
    feedback_.clear();
    const auto result = set_.setProgramByPosition(value == "setlist");
    if (result.failed()) message(result.getErrorMessage());
  };

  edit_.onClick = [this] { setEditing(!editing_); };
  exit_.onClick = [this] { if (onClose) onClose(); };
  previous_.onClick = [this] { set_.step(-1); };
  next_.onClick = [this] { set_.step(1); };
  tuner_.onClick = [this] { if (onTuner) onTuner(); };
  clear_.onClick = [this] {
    services_.meters.clearClip("input");
    services_.meters.clearClip("output");
  };

  lists_.onChange = [this](const juce::String& value) {
    if (value.getIntValue() == set_.selected()) return;
    confirmDelete(false);
    feedback_.clear();
    slot_ = 0;
    set_.select(value.getIntValue());
  };
  slots_.onChange = [this](const juce::String& value) {
    slot_ = value.getIntValue();
    confirmDelete(false);
    feedback_.clear();
    sync();
  };
  presets_.onChange = [this](const juce::String& id) {
    presets_.setValue(id);
    confirmDelete(false);
  };
  name_.onEnter = create_.onClick = [this] { createList(); };
  name_.onEscape = [this] { finishEditing(); };
  erase_.onClick = [this] {
    if (!confirming_) {
      confirmDelete(true);
      message("Press Confirm delete to remove this setlist. Preset files will stay in place.");
    } else {
      confirmDelete(false);
      slot_ = 0;
      const auto result = set_.erase();
      if (result.failed()) message(result.getErrorMessage());
    }
  };
  add_.onClick = [this] {
    confirmDelete(false);
    feedback_.clear();
    const auto result = set_.append(presets_.value().value_or(juce::String{}));
    if (result.failed()) return message(result.getErrorMessage());
    slot_ = set_.size() - 1;
    sync();
  };
  remove_.onClick = [this] {
    confirmDelete(false);
    feedback_.clear();
    displayedSlot_ = -1;  // The next occurrence can have the same index and saved time.
    const auto result = set_.remove(slot_);
    if (result.failed()) message(result.getErrorMessage());
  };
  const auto move = [this](int delta) {
    confirmDelete(false);
    feedback_.clear();
    const int from = slot_;
    slot_ += delta;
    const auto result = set_.move(from, delta);
    if (result.failed()) message(result.getErrorMessage());
  };
  up_.onClick = [move] { move(-1); };
  down_.onClick = [move] { move(1); };
  play_.onClick = [this] {
    confirmDelete(false);
    feedback_.clear();
    set_.play(slot_);
  };
  check_.onClick = [this] {
    confirmDelete(false);
    feedback_.clear();
    if (set_.checking()) set_.cancelCheck();
    else set_.checkAll();
  };

  std::vector<SelectField::Option> presets;
  for (const auto& p : services.presets.presets()) presets.push_back({p.id, p.name, {}});
  if (!presets.empty()) presets_.setValue(presets.front().value);
  presets_.setOptions(std::move(presets));
  set_.changed = [this] { sync(); };
  juce::Desktop::getInstance().addFocusChangeListener(this);
  services_.meters.addListener(this);
  inputClipped_ = services_.meters.clipped("input");
  outputClipped_ = services_.meters.clipped("output");
  updateMonitors();
  sync();
}

LiveView::~LiveView() {
  stopTimer();
  juce::Desktop::getInstance().removeFocusChangeListener(this);
  services_.meters.removeListener(this);
}

void LiveView::visibilityChanged() {
  if (!isVisible()) set_.setArmed(false);
}

juce::String LiveView::clockLabel() const {
  if (second_ >= 0) return cueTimes::display(second_ * 1000);
  return second_ == -2 ? "No position" : "Waiting";
}

void LiveView::timerCallback() {
  set_.followClock();
  const auto ms = services_.backend.liveClockMs();
  const int second = ms < 0 ? ms : ms / 1000;
  if (set_.armed() && std::exchange(second_, second) != second) {
    follow_.setDescription(clockLabel() + ". Return to manual switching.");
    repaint(0, 0, getWidth(), design::kHeaderHeight);
  }
}

void LiveView::exportTrack() {
  if (!set_.hasTimes()) return;
  confirmDelete(false);
  chooser_ = std::make_unique<juce::FileChooser>("Export Program Changes",
      juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Live cues.mid"), "*.mid");
  using Dialog = juce::FileBrowserComponent;
  chooser_->launchAsync(Dialog::saveMode | Dialog::canSelectFiles | Dialog::warnAboutOverwriting,
      [self = juce::Component::SafePointer<LiveView>(this), times = set_.times()](const juce::FileChooser& dialog) {
        if (!self) return;
        const auto dest = dialog.getResult();
        if (dest == juce::File{}) return;
        if (!dest.hasFileExtension("mid;midi")) return self->message("Choose a .mid filename.");
        juce::MemoryOutputStream data;
        const bool ok = cueTimes::writeMidi(times, data) && dest.replaceWithData(data.getData(), data.getDataSize());
        if (!ok) return self->message("Could not save this MIDI file.");
        if (!self->services_.backend.receivesMidiPrograms())
          return self->message("MIDI saved. Use Follow DAW here. VST3 programs select library presets.");
        self->message("MIDI saved. Select PC uses setlist on the receiving instance.", false);
      });
}

bool LiveView::handleShortcut(const juce::KeyPress& key) {
  if (editing_) return false;
  // Printable keys belong to the host until a Live control has focus.
  if (key == juce::KeyPress('T') && hasKeyboardFocus(true)) {
    tuner_.onClick();
    return true;
  }
  // Page-turner pedals often send Page Up/Down instead of arrows. Latch
  // each physical key independently so repeat cannot run through a set.
  const auto step = [&](int code, int& held, PillButton& button) {
    if (key != code || !button.isEnabled()) return false;
    if (!std::exchange(held, code)) button.onClick();
    return true;
  };
  return step(juce::KeyPress::leftKey, heldKeys_[0], previous_) ||
         step(juce::KeyPress::rightKey, heldKeys_[1], next_) ||
         step(juce::KeyPress::pageUpKey, heldKeys_[2], previous_) ||
         step(juce::KeyPress::pageDownKey, heldKeys_[3], next_);
}

void LiveView::releaseStepKeys() {
  for (auto& code : heldKeys_)
    if (code && !juce::KeyPress::isKeyCurrentlyDown(code)) code = 0;
}

void LiveView::globalFocusChanged(juce::Component*) {
  // The host can take focus and receive the release instead of the editor.
  if (getPeer() == nullptr || !getPeer()->isFocused()) heldKeys_.fill(0);
}

void LiveView::message(const juce::String& text, bool warning) {
  warning_ = warning;
  feedback_ = text;
  sync();
}

void LiveView::confirmDelete(bool confirm) {
  if (confirming_ == confirm) return;
  confirming_ = confirm;
  label(erase_, confirm ? "Confirm delete" : "Delete list");
  if (!confirm) feedback_.clear();
  resized();
  repaint();
}

void LiveView::createList() {
  confirmDelete(false);
  const auto result = set_.create(name_.text());
  if (result.failed()) return message(result.getErrorMessage());
  feedback_.clear();
  name_.setText({});
  slot_ = 0;
  sync();
}

bool LiveView::finishEditing() {
  if (!editing_) return false;
  setEditing(false);
  return true;
}

void LiveView::setEditing(bool edit) {
  const bool focus = editor_.hasKeyboardFocus(true);
  lists_.close();
  slots_.close();
  presets_.close();
  programs_.close();
  confirmDelete(false);
  feedback_.clear();
  set_.setArmed(false);
  displayedSlot_ = -1;
  editing_ = edit;
  if (!editing_) set_.cancelCheck();
  label(edit_, editing_ ? "Done" : "Edit setlists");
  edit_.setLeadingIcon(editing_ ? Icon::Check : Icon::Pencil, 16);
  editor_.setVisible(editing_);
  if (focus && !editing_) edit_.grabKeyboardFocus();
  slot_ = juce::jmax(0, set_.current());
  sync();
}

void LiveView::updateEditor() {
  const bool hadFocus = editor_.hasKeyboardFocus(true);
  const bool custom = set_.selected() > 0;
  const bool entries = set_.size() > 0;
  slot_ = juce::jlimit(0, juce::jmax(0, set_.size() - 1), slot_);
  std::vector<SelectField::Option> lists, slots;
  for (const auto& list : set_.lists())
    lists.push_back({juce::String(static_cast<int>(lists.size())), list.name, {}});
  lists_.setDisabled(lists.size() < 2);
  lists_.setOptions(std::move(lists));
  lists_.setValue(juce::String(set_.selected()));
  const bool canRoute = custom && services_.backend.receivesMidiPrograms();
  programs_.setDisabled(!canRoute);
  programs_.setValue(canRoute && set_.lists()[set_.selected()].programByPosition ? "setlist" : "library");
  for (int i = 0; i < set_.size(); ++i) {
    // Keep availability in the visible and spoken field value, even
    // with the menu closed or a preset name wider than the field.
    const auto status = set_.switching() && i == set_.cue() ? "Loading   "
                      : set_.error(i).isNotEmpty() ? "Unavailable   "
                      : i < set_.checked() ? "Offline OK   " : "";
    const auto hint = custom ? cueTimes::display(set_.times()[i]) : juce::String{};
    slots.push_back({juce::String(i), position(i) + "   " + status + set_.slots()[i].name, hint});
  }
  const int ms = custom && entries ? set_.times()[slot_] : -1;
  // A background preload can finish while the musician is typing.
  // A conflicting edit can replace the slot without changing its index or time.
  if (displayedReload_ != set_.reloadCount() || displayedSlot_ != slot_ ||
      displayedList_ != set_.selected() || displayedTime_ != ms) {
    displayedReload_ = set_.reloadCount();
    displayedSlot_ = slot_;
    displayedList_ = set_.selected();
    displayedTime_ = ms;
    time_.setText(cueTimes::display(ms));
  }
  time_.setEnabled(custom && entries);
  setTime_.setEnabled(custom && entries);
  clearTime_.setEnabled(ms >= 0);
#if JUCE_IOS || JUCE_ANDROID
  midi_.setVisible(false);
#endif
  midi_.setEnabled(set_.hasTimes());
  slots_.setDisabled(set_.size() < 2);
  slots_.setOptions(std::move(slots));
  if (entries) slots_.setValue(juce::String(slot_));
  else slots_.setValue(std::nullopt);
  slots_.setDescription(entries ? "Position " + juce::String(slot_ + 1) + " of " + juce::String(set_.size())
                                : juce::String());
  presets_.setDisabled(!custom || presets_.options().size() < 2);
  add_.setEnabled(custom && !presets_.options().empty());
  up_.setEnabled(custom && slot_ > 0);
  down_.setEnabled(custom && slot_ + 1 < set_.size());
  remove_.setEnabled(custom && entries);
  erase_.setEnabled(custom);
  play_.setEnabled(entries);
  check_.setEnabled(entries);
  label(check_, set_.checking() ? "Stop check" : "Check offline");
  // JUCE drops focus when a move reaches either end or the focused
  // control becomes disabled after a removal. Stay in the editor.
  if (hadFocus && !editor_.hasKeyboardFocus(true)) {
    if (slots_.getWantsKeyboardFocus()) slots_.grabKeyboardFocus();
    else if (add_.isEnabled()) add_.grabKeyboardFocus();
    else edit_.grabKeyboardFocus();
  }
}

juce::String LiveView::cueAction() const {
  return set_.missed() ? "Skipped" : set_.switching() ? "Loading" : "Next";
}

juce::String LiveView::cueStatus() const {
  if (set_.switching() || set_.cue() < 0) return {};
  const auto& error = set_.error(set_.cue());
  if (error.isNotEmpty()) return error;
  return set_.ready() ? "Offline ready" : "Preparing";
}

juce::String LiveView::cueLabel() const {
  const auto i = set_.cue();
  if (i < 0 && set_.armed()) return "Last timed cue. Manual controls stay available.";
  if (i < 0) return set_.selected() ? "Edit setlists to add presets" : "Save a preset to get started";
  auto prompt = cueAction() + "   " + position(i) + "   " + set_.slots()[i].name;
  if (set_.armed()) prompt += " at " + cueTimes::display(set_.times()[i]);
  if (const auto status = cueStatus(); status.isNotEmpty()) prompt += "   /   " + status;
  return prompt;
}

juce::String LiveView::checkLabel() const {
  if (feedback_.isNotEmpty()) return feedback_;
  if (set_.checking())
    return "Checking offline   " + juce::String(set_.checked() + 1) + " / " + juce::String(set_.size());
  if (set_.switching() || set_.missed()) return cueLabel();
  if (set_.size() && set_.error(slot_).isNotEmpty()) return set_.error(slot_);
  if (set_.size() && set_.checked() == set_.size())
    return set_.failed() ? juce::String(set_.failed()) + " unavailable. See setlist positions."
                         : juce::String("All entries available offline");
  if (!set_.selected()) return "Create a setlist to play your presets in a different order.";
  return cueLabel();
}

void LiveView::sync() {
  if (editing_) updateEditor();
  follow_.setVisible(!editing_ && set_.hasTimes());
  follow_.setEnabled(!set_.switching());
  const bool host = services_.backend.liveUsesHostClock();
  label(follow_, set_.armed() ? "Stop cues" : host ? "Follow DAW" : "Start cues");
  follow_.setDescription(set_.armed() ? clockLabel() + ". Return to manual switching."
      : host ? "Switch at song times during playback and recording." : "Start from zero on the audio device clock.");
  if (set_.armed()) {
    if (!isTimerRunning()) startTimer(10);
  } else {
    stopTimer();
    second_ = -3;
  }
  previous_.setHelpText(editing_ ? juce::String{} : help::text(help::Key::livePrevious));
  next_.setHelpText(editing_ ? juce::String{} : help::text(help::Key::liveNext));
  tuner_.setHelpText(editing_ ? juce::String{} : help::text(help::Key::liveTuner));
  previous_.setEnabled(set_.size() > 0);
  next_.setEnabled(set_.size() > 0);
  const auto& active = services_.chain.state().preset;
  const auto now = active ? active->name : juce::String("Current rig");
  // The wide gaps and slash separate fields visually. Speak pauses instead.
  const auto status = (editing_ ? checkLabel() : cueLabel()).replace("   /   ", ". ").replace("   ", " ");
  const auto location = set_.current() >= 0 ? juce::String(set_.current() + 1) + " of " + juce::String(set_.size()) + ". "
                                            : juce::String();
  const auto mode = set_.armed() ? "Timed cues on. " : follow_.isVisible() ? "Manual. " : "";
  const auto summary = set_.lists()[set_.selected()].name + ". " + mode + location + now + ". " + status;
  setDescription(summary);
  if ((!set_.checking() || feedback_.isNotEmpty()) && summary != spoken_) {
    spoken_ = summary;
    help::announce(summary);
  }
  resized();
  repaint();
}

void LiveView::meterChanged(const juce::String& id) {
  if (id != "input" && id != "output") return;
  auto& previous = id == "input" ? inputClipped_ : outputClipped_;
  const bool clipped = services_.meters.clipped(id);
  if (clipped != previous) {
    previous = clipped;
    if (clipped && isShowing()) help::announce(id == "input" ? "Input clipping" : "Output clipping");
  }
  updateMonitors();
}

void LiveView::updateMonitors() {
  const auto& meters = services_.meters;
  const auto signal = [&](const char* id) {
    return meters.clipped(id) ? juce::String("clipped") : juce::String(meters.level(id), 1) + " dB";
  };
  clear_.setDescription("Input " + signal("input") + ". Output " + signal("output") +
                        ". CPU " + juce::String(meters.cpuPercent(), 1) + " percent.");
  repaint(monitors_);
}

void LiveView::resized() {
  auto area = getLocalBounds().reduced(kMargin, 0);
  auto top = area.removeFromTop(design::kHeaderHeight).reduced(0, 12);
  exit_.setBounds(top.removeFromRight(112));
  top.removeFromRight(12);
  edit_.setBounds(top.removeFromRight(144));
  top.removeFromRight(12);
  follow_.setBounds(top.removeFromRight(136));

  auto footer = area.removeFromBottom(kMonitorHeight);
  clear_.setBounds(footer.removeFromRight(112).withSizeKeepingCentre(112, 38));
  monitors_ = footer.withTrimmedRight(24);
  area.removeFromBottom(20);
  auto controls = area.removeFromBottom(64);
  previous_.setBounds(controls.removeFromLeft(300));
  tuner_.setBounds(controls.removeFromRight(200));
  next_.setBounds(controls.reduced(form::kControlGap, 0));

  readout_ = area.reduced(0, 20);
  // Stretch the gaps between rows with the window, keeping the title
  // and controls together on a tall display.
  const auto panel = readout_.withSizeKeepingCentre(readout_.getWidth(), juce::jmin(346, readout_.getHeight()));
  editor_.setBounds(panel.withTrimmedTop(40));
  auto fields = editor_.getLocalBounds().reduced(kFormInset, 10);
  const int height = form::fieldHeight();
  const int gap = (fields.getHeight() - 5 * height) / 4;
  auto first = fields.removeFromTop(height).withTrimmedLeft(kLabelWidth);
  lists_.setBounds(first.removeFromLeft(280));
  first.removeFromLeft(12);
  erase_.setBounds(first.removeFromLeft(144));
  create_.setBounds(first.removeFromRight(104));
  name_.setBounds(first.withTrimmedLeft(28).withTrimmedRight(12));

  fields.removeFromTop(gap);
  auto second = fields.removeFromTop(height).withTrimmedLeft(kLabelWidth);
  add_.setBounds(second.removeFromRight(144));
  presets_.setBounds(second.withTrimmedRight(12));

  fields.removeFromTop(gap);
  auto third = fields.removeFromTop(height).withTrimmedLeft(kLabelWidth);
  for (auto* b : {&play_, &remove_, &down_, &up_}) {
    b->setBounds(third.removeFromRight(112));
    // Keep the destructive edit away from the audition target.
    third.removeFromRight(b == &play_ ? 32 : 12);
  }
  slots_.setBounds(third);
  fields.removeFromTop(gap);
  auto timing = fields.removeFromTop(height).withTrimmedLeft(kLabelWidth);
  time_.setBounds(timing.removeFromLeft(148));
  timing.removeFromLeft(12);
  setTime_.setBounds(timing.removeFromLeft(112));
  timing.removeFromLeft(12);
  clearTime_.setBounds(timing.removeFromLeft(112));
  midi_.setBounds(timing.removeFromRight(144));
  auto actions = fields.removeFromBottom(height);
  check_.setBounds(actions.removeFromRight(144));
  actions.removeFromRight(form::kControlGap);
  programs_.setBounds(actions.removeFromRight(184));
}

void LiveView::paintMonitors(juce::Graphics& g) const {
  const auto& meters = services_.meters;
  auto row = monitors_.reduced(0, 20);
  const int width = (row.getWidth() - 144) / 2;
  for (const auto& id : {juce::String("input"), juce::String("output")}) {
    auto channel = row.removeFromLeft(width).withTrimmedRight(36);
    const auto db = meters.level(id);
    const bool clip = meters.clipped(id);
    const auto info = channel.removeFromTop(20);
    paint::text(g, id == "input" ? "Input" : "Output", info, Fonts::sans(15, true), theme::kWhite);
    paint::text(g, clip ? "CLIP" : juce::String(db, 1) + " dB", info, Fonts::mono(14),
                clip ? theme::kBrandYellow : theme::kMuted, juce::Justification::centredRight);
    // Same dB thresholds, colour ramp and latching final LED as the rig.
    constexpr float dot = 8, gap = 6;
    const DotRail rail{dot, gap, DotRail::countForStrip(channel.getWidth(), dot, gap), false};
    rail.paint(g, rail.boxAt({static_cast<float>(channel.getX()), channel.getBottom() - dot}), db, clip);
  }
  const auto cpu = meters.cpuPercent();
  Icons::draw(g, Icon::Gauge, row.removeFromLeft(28).toFloat().withSizeKeepingCentre(20, 20), theme::kMuted);
  paint::text(g, "CPU " + juce::String(cpu, 1) + "%", row.withTrimmedLeft(6), Fonts::mono(15, true),
              cpu >= 100 ? theme::kBrandYellow : theme::kWhite);
}

void LiveView::paintEditor(juce::Graphics& g, const juce::String& title) const {
  const auto box = editor_.getBounds();
  auto heading = box.withHeight(28).translated(0, -40);
  // Show the order around the edited slot even with the picker closed.
  // Playing and selected may point at different occurrences of a preset.
  if (set_.size() > 1) {
    const int count = juce::jmin(set_.size(), 3);
    const int first = juce::jlimit(0, set_.size() - count, slot_ - 1);
    const int width = heading.getWidth() / 5;
    auto order = heading.removeFromRight(count * width);
    for (int i = first; i < first + count; ++i) {
      auto item = order.removeFromLeft(width).withTrimmedLeft(16);
      const auto ink = i == slot_ ? theme::kBrandYellow : theme::kMuted;
      paint::text(g, position(i), item.removeFromLeft(36), Fonts::mono(15, true), ink);
      paint::text(g, set_.slots()[i].name, item, Fonts::sans(16, i == slot_), ink);
    }
  }
  paint::text(g, "Playing", heading.removeFromLeft(74), Fonts::sans(16), theme::kMuted);
  paint::text(g, title, heading, Fonts::sans(22, true), theme::kWhite);
  paint::fill(g, box.toFloat(), theme::kPanelCorner, theme::kSurface);
  paint::border(g, box.toFloat(), theme::kPanelCorner, theme::kBorder);
  const auto caption = [&](const char* text, const juce::Component& field) {
    const auto line = field.getBounds().translated(box.getX(), box.getY());
    paint::text(g, text, line.withWidth(kLabelWidth).translated(-kLabelWidth, 0),
                Fonts::sans(form::kLabelPx, true), theme::kWhite);
  };
  caption("Setlist", lists_);
  caption("Preset", presets_);
  caption("Position", slots_);
  caption("Cue time", time_);
  const auto hint = clearTime_.getBounds().withRight(midi_.getX() - 12)
      .withLeft(clearTime_.getRight() + 16).translated(box.getX(), box.getY());
  paint::text(g, "Optional, from song start", hint, Fonts::sans(form::kBodyPx), theme::kMuted);

  auto status = box.reduced(kFormInset, 0).withY(box.getY() + check_.getY()).withHeight(check_.getHeight());
  const int divider = box.getY() + (time_.getBottom() + check_.getY()) / 2;
  paint::hairlineH(g, status.toFloat().getX(), status.toFloat().getRight(), static_cast<float>(divider),
                   theme::kBorder);
  status.removeFromRight(check_.getWidth() + programs_.getWidth() + 2 * form::kControlGap);
  const bool warning = (warning_ && feedback_.isNotEmpty()) || set_.missed() || (!set_.checking() && set_.failed() > 0);
  const bool checked = !set_.checking() && !set_.switching() && set_.size() && set_.checked() == set_.size();
  const auto icon = warning ? Icon::TriangleAlert : checked ? Icon::Check : Icon::Info;
  const auto colour = warning ? theme::kBrandYellow : checked ? theme::kWhite : theme::kMuted;
  Icons::draw(g, icon, status.removeFromLeft(18).toFloat().withSizeKeepingCentre(18, 18), colour);
  paint::text(g, checkLabel(), status.withTrimmedLeft(10), Fonts::sans(form::kBodyPx), colour);
}

void LiveView::paintCue(juce::Graphics& g, juce::Rectangle<int> box) const {
  paint::fill(g, box.toFloat(), theme::kPanelCorner, theme::kSurfaceRaised);
  auto row = box.reduced(kMargin, 0);
  const int cue = set_.cue();
  if (cue < 0) {
    paint::text(g, cueLabel(), row, Fonts::sans(18), theme::kMuted, juce::Justification::centred);
    return;
  }
  // Reserve the status first so a long name cannot hide a failed load.
  const bool failed = !set_.switching() && set_.error(cue).isNotEmpty();
  const auto action = set_.armed() ? cueTimes::display(set_.times()[cue]) : cueAction() + "  " + position(cue);
  paint::text(g, action, row.removeFromLeft(138), Fonts::mono(17, true),
              failed ? theme::kBrandYellow : theme::kMuted);
  const auto status = cueStatus();
  if (status.isNotEmpty()) {
    const auto font = Fonts::sans(16, true);
    const int iconWidth = failed || set_.ready() ? 28 : 0;
    const auto width = juce::jmin(row.getWidth() / 2, juce::roundToInt(Fonts::width(font, status)) + iconWidth + 2);
    auto feedback = row.removeFromRight(width);
    if (iconWidth > 0)
      Icons::draw(g, failed ? Icon::TriangleAlert : Icon::Check,
                  feedback.removeFromLeft(iconWidth).toFloat().withSizeKeepingCentre(20, 20), theme::kBrandYellow);
    g.setColour(failed ? theme::kBrandYellow : theme::kWhite);
    g.setFont(font);
    g.drawFittedText(status, feedback, juce::Justification::centredRight, 2, 0.9f);
  }
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(24, true));
  g.drawFittedText(set_.slots()[cue].name, row.withTrimmedRight(20), juce::Justification::centredLeft, 2, 0.85f);
}

void LiveView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  const auto footer = getLocalBounds().removeFromBottom(kMonitorHeight);
  g.setColour(theme::kSurfaceRaised);
  g.fillRect(footer);
  paint::hairlineH(g, 0, footer.toFloat().getRight(), footer.toFloat().getY(), theme::kBorder);
  if (g.clipRegionIntersects(monitors_)) paintMonitors(g);
  if (g.getClipBounds().getY() >= footer.getY()) return;

  auto header = getLocalBounds().removeFromTop(design::kHeaderHeight).reduced(kMargin, 0);
  Brand::drawLogo(g, header.removeFromLeft(160).toFloat().withSizeKeepingCentre(160, 24));
  header.removeFromLeft(24);
  paint::text(g, "LIVE", header.removeFromLeft(72), Fonts::mono(18, true), theme::kBrandYellow);
  header = header.withRight((follow_.isVisible() ? follow_.getX() : edit_.getX()) - 20);
  if (set_.armed()) {
    paint::text(g, clockLabel(), header.removeFromRight(132), Fonts::mono(17, true),
                theme::kBrandYellow, juce::Justification::centredRight);
  }
  paint::text(g, set_.lists()[set_.selected()].name, header,
              Fonts::sans(20, true), theme::kWhite);
  paint::hairlineH(g, 0, static_cast<float>(getWidth()), design::kHeaderHeight - 1, theme::kBorder);

  const auto& current = services_.chain.state().preset;
  const auto title = current ? current->name : juce::String("Current rig");
  if (editing_) return paintEditor(g, title);
  auto body = readout_;
  paintCue(g, body.removeFromBottom(68));
  body = body.withSizeKeepingCentre(body.getWidth(), juce::jmin(176, body.getHeight()));
  const auto index = set_.current();
  const auto playing = index >= 0 ? "Playing   " + position(index) + " / " + position(set_.size() - 1)
                                  : juce::String("Playing");
  paint::text(g, playing, body.removeFromTop(32), Fonts::mono(18, true), theme::kMuted, juce::Justification::centred);
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(74, true));
  g.drawFittedText(title, body, juce::Justification::centred, 2, 0.7f);
}

}  // namespace t3k::ui
