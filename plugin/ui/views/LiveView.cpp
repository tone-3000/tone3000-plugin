#include "LiveView.h"

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Theme.h"

namespace t3k::ui {
namespace {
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
  addChildComponent(editor_);
  for (auto* b : {&create_, &erase_, &add_, &remove_, &up_, &down_, &play_, &check_}) editor_.addAndMakeVisible(b);
  for (auto* select : {&lists_, &presets_, &slots_}) editor_.addAndMakeVisible(select);
  editor_.addAndMakeVisible(name_);
  name_.setAccessibleLabel("New setlist name");
  name_.setPlaceholder("New setlist name");
  presets_.setPlaceholder("No saved presets");
  slots_.setPlaceholder("No entries");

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
    error_.clear();
    slot_ = 0;
    set_.select(value.getIntValue());
  };
  slots_.onChange = [this](const juce::String& value) {
    slot_ = value.getIntValue();
    confirmDelete(false);
    error_.clear();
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
    error_.clear();
    const auto result = set_.append(presets_.value().value_or(juce::String{}));
    if (result.failed()) return message(result.getErrorMessage());
    slot_ = set_.size() - 1;
    sync();
  };
  remove_.onClick = [this] {
    confirmDelete(false);
    error_.clear();
    const auto result = set_.remove(slot_);
    if (result.failed()) message(result.getErrorMessage());
  };
  const auto move = [this](int delta) {
    confirmDelete(false);
    error_.clear();
    const int from = slot_;
    slot_ += delta;
    const auto result = set_.move(from, delta);
    if (result.failed()) message(result.getErrorMessage());
  };
  up_.onClick = [move] { move(-1); };
  down_.onClick = [move] { move(1); };
  play_.onClick = [this] {
    confirmDelete(false);
    error_.clear();
    set_.play(slot_);
  };
  check_.onClick = [this] {
    confirmDelete(false);
    error_.clear();
    if (set_.checking()) set_.cancelCheck();
    else set_.checkAll();
  };

  std::vector<SelectField::Option> presets;
  for (const auto& p : services.presets.presets()) presets.push_back({p.id, p.name, {}});
  if (!presets.empty()) presets_.setValue(presets.front().value);
  presets_.setOptions(std::move(presets));
  set_.changed = [this] { sync(); };
  services_.meters.addListener(this);
  inputClipped_ = services_.meters.clipped("input");
  outputClipped_ = services_.meters.clipped("output");
  updateMonitors();
  sync();
}

LiveView::~LiveView() { services_.meters.removeListener(this); }

void LiveView::message(const juce::String& text) {
  error_ = text;
  sync();
}

void LiveView::confirmDelete(bool confirm) {
  if (confirming_ == confirm) return;
  confirming_ = confirm;
  label(erase_, confirm ? "Confirm delete" : "Delete list");
  if (!confirm) error_.clear();
  resized();
  repaint();
}

void LiveView::createList() {
  confirmDelete(false);
  const auto result = set_.create(name_.text());
  if (result.failed()) return message(result.getErrorMessage());
  error_.clear();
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
  confirmDelete(false);
  error_.clear();
  editing_ = edit;
  if (!editing_) set_.cancelCheck();
  label(edit_, editing_ ? "Done" : "Edit setlists");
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
  for (int i = 0; i < set_.size(); ++i) {
    // Keep availability in the visible and spoken field value, even
    // with the menu closed or a preset name wider than the field.
    const auto status = set_.switching() && i == set_.cue() ? "Loading   "
                      : set_.error(i).isNotEmpty() ? "Unavailable   "
                      : i < set_.checked() ? "Offline OK   " : "";
    slots.push_back({juce::String(i), position(i) + "   " + status + set_.slots()[i].name, {}});
  }
  slots_.setDisabled(set_.size() < 2);
  slots_.setOptions(std::move(slots));
  if (entries) slots_.setValue(juce::String(slot_));
  else slots_.setValue(std::nullopt);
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

juce::String LiveView::cueLabel() const {
  if (set_.cue() < 0) return set_.selected() ? "Edit setlists to add presets" : "Save a preset to get started";
  const auto i = set_.cue();
  const auto prefix = set_.missed() ? "Skipped   " : set_.switching() ? "Loading   " : "Next   ";
  const auto prompt = prefix + position(i) + "   " + set_.slots()[i].name;
  if (set_.switching()) return prompt;
  if (set_.error(i).isNotEmpty()) return prompt + "   /   " + set_.error(i);
  return prompt + (set_.ready() ? "   /   Offline ready" : "   /   Preparing");
}

juce::String LiveView::checkLabel() const {
  if (error_.isNotEmpty()) return error_;
  if (set_.checking())
    return "Checking offline   " + juce::String(set_.checked() + 1) + " / " + juce::String(set_.size());
  if (set_.switching() || set_.missed()) return cueLabel();
  if (set_.size() && set_.error(slot_).isNotEmpty()) return set_.error(slot_);
  if (set_.size() && set_.checked() == set_.size())
    return set_.failed() ? juce::String(set_.failed()) + " unavailable. See setlist positions."
                         : juce::String("All entries available offline");
  if (!set_.selected()) return "All presets follows your library. Create a setlist to arrange your own order.";
  return cueLabel();
}

void LiveView::sync() {
  if (editing_) updateEditor();
  previous_.setEnabled(set_.size() > 0);
  next_.setEnabled(set_.size() > 0);
  const auto& active = services_.chain.state().preset;
  const auto now = active ? active->name : juce::String("Current rig");
  // The wide gaps and slash separate fields visually. Speak pauses instead.
  const auto status = (editing_ ? checkLabel() : cueLabel()).replace("   /   ", ". ").replace("   ", " ");
  const auto location = set_.current() >= 0 ? juce::String(set_.current() + 1) + " of " + juce::String(set_.size()) + ". "
                                            : juce::String();
  const auto summary = set_.lists()[set_.selected()].name + ". " + location + now + ". " + status;
  setDescription(summary);
  if ((!set_.checking() || error_.isNotEmpty()) && summary != spoken_) {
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
                        ". DSP " + juce::String(meters.cpuPercent(), 1) + " percent.");
  repaint(monitors_);
}

void LiveView::resized() {
  auto area = getLocalBounds().reduced(36, 24);
  auto top = area.removeFromTop(40);
  exit_.setBounds(top.removeFromRight(112));
  top.removeFromRight(12);
  edit_.setBounds(top.removeFromRight(136));

  auto footer = area.removeFromBottom(52);
  clear_.setBounds(footer.removeFromRight(112).withSizeKeepingCentre(112, 36));
  monitors_ = footer;
  area.removeFromBottom(30);
  auto controls = area.removeFromBottom(72);
  previous_.setBounds(controls.removeFromLeft(292));
  tuner_.setBounds(controls.removeFromRight(200));
  next_.setBounds(controls.reduced(16, 0));

  readout_ = area.reduced(0, 20);
  editor_.setBounds(readout_.withSizeKeepingCentre(readout_.getWidth(), 142).translated(0, -4));
  auto fields = editor_.getLocalBounds();
  auto first = fields.removeFromTop(38);
  erase_.setBounds(first.removeFromRight(144));
  first.removeFromRight(12);
  create_.setBounds(first.removeFromRight(98));
  first.removeFromRight(12);
  lists_.setBounds(first.removeFromLeft(340));
  name_.setBounds(first.withTrimmedLeft(12));

  fields.removeFromTop(14);
  auto second = fields.removeFromTop(38);
  check_.setBounds(second.removeFromRight(144));
  second.removeFromRight(12);
  add_.setBounds(second.removeFromRight(132));
  presets_.setBounds(second.withTrimmedRight(12));

  fields.removeFromTop(14);
  for (auto* b : {&play_, &remove_, &down_, &up_}) {
    b->setBounds(fields.removeFromRight(112));
    fields.removeFromRight(12);
  }
  slots_.setBounds(fields);
}

void LiveView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  // Only the bottom strip needs to paint at meter rate.
  if (g.clipRegionIntersects(monitors_)) {
    const auto& meters = services_.meters;
    auto row = monitors_;
    g.setFont(Fonts::mono(15, true));
    for (const auto& id : {juce::String("input"), juce::String("output")}) {
      auto channel = row.removeFromLeft(336).withTrimmedRight(32);
      const auto db = meters.level(id);
      const bool clip = meters.clipped(id);
      auto info = channel.removeFromTop(26);
      g.setColour(theme::kWhite);
      g.drawText(id.toUpperCase(), info, juce::Justification::centredLeft);
      g.setColour(clip ? theme::kBrandYellow : theme::kMuted);
      g.drawText(clip ? "CLIP" : juce::String(db, 1) + " dB", info, juce::Justification::centredRight);
      channel = channel.withHeight(10).translated(0, 5);
      g.setColour(theme::kHighlight);
      g.fillRect(channel);
      g.setColour(clip ? theme::kBrandRed : theme::kWhite);
      const auto level = juce::jlimit(0.0f, 1.0f, 1.0f - db / MeterStore::kFloorDb);
      g.fillRect(channel.withWidth(juce::roundToInt(channel.getWidth() * level)));
    }
    const auto cpu = meters.cpuPercent();
    g.setColour(cpu >= 100 ? theme::kBrandYellow : theme::kWhite);
    g.drawText("DSP  " + juce::String(cpu, 1) + "%", row, juce::Justification::centredLeft);
  }
  if (g.getClipBounds().getY() >= monitors_.getY()) return;

  g.setColour(theme::kBrandYellow);
  g.setFont(Fonts::mono(22, true));
  g.drawText("LIVE", 36, 24, 90, 40, juce::Justification::centredLeft);
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(21, true));
  g.drawText(set_.lists()[set_.selected()].name, 128, 24, edit_.getX() - 152, 40, juce::Justification::centredLeft);
  g.setColour(theme::kBorder);
  g.drawHorizontalLine(83, 36, static_cast<float>(getWidth() - 36));

  const auto& current = services_.chain.state().preset;
  const auto title = current ? current->name : juce::String("Current rig");
  auto body = readout_;
  if (editing_) {
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(22, true));
    g.drawText("Playing   " + title, body.removeFromTop(48), juce::Justification::centredLeft);
    g.setColour(error_.isEmpty() ? theme::kMuted : theme::kBrandYellow);
    g.setFont(Fonts::sans(16));
    g.drawText(checkLabel(), body.removeFromBottom(40), juce::Justification::centredLeft);
    return;
  }

  auto centre = body.withSizeKeepingCentre(body.getWidth(), 202);
  g.setFont(Fonts::mono(19, true));
  g.setColour(theme::kMuted);
  const auto index = set_.current();
  const auto action = index >= 0 ? position(index) + " / " + juce::String(set_.size()) : juce::String("PLAYING");
  g.drawText(action, centre.removeFromTop(30), juce::Justification::centred);
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(74, true));
  g.drawFittedText(title, centre.removeFromTop(118), juce::Justification::centred, 2, 0.7f);
  const bool failed = set_.cue() >= 0 && set_.error(set_.cue()).isNotEmpty();
  g.setColour(failed ? theme::kBrandYellow : theme::kLinkBlue);
  g.setFont(Fonts::sans(23, true));
  g.drawFittedText(cueLabel(), centre, juce::Justification::centred, 2, 0.85f);
}

}  // namespace t3k::ui
