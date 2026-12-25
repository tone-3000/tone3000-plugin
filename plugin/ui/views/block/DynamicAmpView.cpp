#include "DynamicAmpView.h"

#include <algorithm>
#include <array>

#include "../../../include/CaptureChannels.h"
#include "core/Fonts.h"
#include "core/Theme.h"
#include "model/VarReader.h"
#include "widgets/Accessible.h"
#include "widgets/Knob.h"
#include "widgets/SegmentedText.h"
#include "widgets/TextField.h"

namespace t3k::ui {

namespace {
constexpr int kInset = 16, kRowHeight = 28, kFirstRow = 68, kCellWidth = 62, kChannelWidth = 112;
constexpr int kCaptures = capturegrid::maxCaptures, kAxes = capturegrid::numAxes;

juce::String dialText(float value) {
  return value < 0 ? juce::String() : juce::String(value * 10, 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".");
}

// Empty means unmeasured. Refuse partial numbers instead of silently turning
// them into zero or truncating them at the first unrecognised character.
bool parseSetting(juce::String text, float& value) {
  text = text.trim().replaceCharacter(',', '.');
  if (text.isEmpty()) return true;
  if (!text.containsOnly("0123456789.") || text == "." || text.indexOfChar('.') != text.lastIndexOfChar('.'))
    return false;
  const auto number = text.getDoubleValue();
  if (!(number >= 0 && number <= 10)) return false;
  value = static_cast<float>(number / 10);
  return true;
}
}  // namespace

// The active capture stays in the first row. The others may be replaced
// or removed. The dropdown lists only models from this tone.
class DynamicAmpView::Setup : public juce::Component {
public:
  Setup(const std::vector<Model>& models, int active, const DynamicAmpState& state)
      : models_(models),
        mode_({{"AUTO", "Auto: read amp settings from capture names.", nullptr, 0},
               {"MANUAL", "Manual: enter the settings used for each capture.", nullptr, 0}},
              SegmentedText::selection()) {
    addAndMakeVisible(mode_);
    addAndMakeVisible(channels_);
    addChildComponent(drive_);
    const bool match = state.enabled && !state.models.empty() && static_cast<bool>(state.models[0].raw["dynamicDrive"]);
    drive_.select(match ? 1 : 0);
    drive_.onCellClick = [this](int i) {
      drive_.select(i);
      if (changed) changed();
    };
    mode_.onCellClick = [this](int i) {
      modeChosen_ = true;
      manual = i == 1;
      refresh();
    };
    channels_.setOn(0, !state.channels.empty());
    channels_.onCellClick = [this](int) {
      channels_.setOn(0, !channels_.isOn(0));
      if (suggestChannels_) propose();
      refresh();
    };
    for (int a = 0; a < kAxes; ++a) {
      auto& label = labels_[a];
      label.setAccessibleLabel("Knob " + juce::String(a + 1) + " name");
      label.setHelpText("Name this control as it appears on the amp or pedal. Use up to 12 characters.");
      label.setFontSize(12);
      label.setPadding(1, 2, 2);
      label.setJustification(juce::Justification::centred);
      label.setCornerRadius(5);
      label.onChange = [this](const juce::String&) {
        modeChosen_ = true;
        validate();
      };
      if (state.enabled && !state.models.empty()) {
        label.setText(state.models.front().raw["dynamicLabels"][capturegrid::ids[a]].toString());
        // A saved manual bank may predate pedal aliases. Preserve its real
        // dial names (and Match Drive eligibility) on an unchanged Apply.
        if (state.manualAxis.isNotEmpty() && label.text().isEmpty())
          for (const auto& axis : state.axes)
            if (axis.id == capturegrid::ids[a]) label.setText(axis.label);
      }
      addChildComponent(label);
    }
    for (int i = 0; i < kCaptures; ++i) {
      auto& row = rows_[i];
      const auto name = "Capture " + juce::String(i + 1);
      row.pick.setName(name);
      row.pick.setTitle(name);
      row.pick.setDisabled(i == 0);
      // Long packs can fill the full 264 px menu. The lower rows have
      // room for it above the field, even at minimum window height.
      row.pick.setOpensAbove(i >= 2);
      row.pick.setPlaceholder("Add capture");
      row.pick.onChange = [this, i](const juce::String& value) {
        if (value.getIntValue() == rows_[i].index) return;
        suggestChannels_ = false;
        select(i, value.getIntValue());
        refresh();
      };
      addChildComponent(row.pick);
      row.channel.setPlaceholder("Name");
      row.channel.setAccessibleLabel(name + " channel");
      row.channel.setHelpText("Use up to 16 characters. Give captures of the same channel the same name.");
      row.channel.setCornerRadius(5);
      row.channel.setPadding(1, 6, 6);
      row.channel.onChange = [this](const juce::String&) {
        suggestChannels_ = false;
        validate();
      };
      addChildComponent(row.channel);
      for (int a = 0; a < kAxes; ++a) {
        auto& field = row.fields[a];
        field.setFont(Fonts::mono(13));
        field.setCornerRadius(5);
        field.setPadding(1, 3, 3);
        field.setJustification(juce::Justification::centred);
        field.onChange = row.channel.onChange;
        addChildComponent(field);
      }
    }

    int anchor = -1;
    for (const auto& model : models) {
      if (model.id == active) anchor = static_cast<int>(names_.size());
      names_.push_back(model.name.toStdString());
    }
    if (anchor >= 0) {
      select(0, anchor);
      int row = 1;
      if (state.enabled) {
        manual = state.manualAxis.isNotEmpty();
        for (size_t j = 0; j < state.models.size(); ++j) {
          const auto& saved = state.models[j];
          auto found = std::find_if(models.begin(), models.end(), [&](const Model& m) { return m.id == saved.id; });
          if (found == models.end()) continue;
          const int index = static_cast<int>(found - models.begin());
          if (index != anchor && row >= kCaptures) continue;
          const int target = index == anchor ? 0 : row++;
          select(target, index, saved.raw);
          // Legacy single-axis sweeps have no per-file values. Their stops
          // follow saved order, even when the editor moves the anchor first.
          if (manual && state.manualAxis != "custom" && state.axes.size() == 1 &&
              j < state.axes.front().stops.size()) {
            for (int a = 0; a < kAxes; ++a)
              rows_[target].fields[a].setText(state.manualAxis == capturegrid::ids[a]
                  ? dialText(static_cast<float>(state.axes.front().stops[j])) : juce::String());
          }
        }
      } else {
        suggestChannels_ = true;
        propose();
      }
    }
    refresh();
  }

  std::function<void()> changed;
  bool manual = false;
  bool valid() const { return error_.isEmpty(); }

  juce::String guidance() const {
    if (!valid()) return error_;
    if (channels_.isOn(0))
      return juce::String(bank_.groups) + " channels. Only settings that vary within a channel become knobs.";
    const auto& grid = bank_.channels[0].grid;
    const auto next = capturegrid::suggest(grid);
    if (next.row < 0) return "Keep the same amp, channel and recording setup.";
    const auto& dial = captions_[next.axis];
    const juce::String value = dialText(next.value);
    const juce::String action = grid.count == kCaptures ? "Check separately" : "Next capture";
    if (std::count(grid.active.begin(), grid.active.end(), true) == 1)
      return action + " at " + dial + " " + value + ". Keep all other settings fixed.";
    int row = 0, selected = 0;
    for (const auto& entry : rows_) {
      ++row;
      if (entry.index >= 0 && selected++ == next.row) break;
    }
    const auto reason = next.linked ? dial + " always changes with other dials. "
                                   : grid.rectangular ? action + ". " : juce::String("Missing combination. ");
    return reason + "Copy row " + juce::String(row) + " and change only " + dial + " to " + value + ".";
  }

  juce::var payload() const {
    juce::Array<juce::var> result;
    for (const auto& row : rows_) {
      if (row.index < 0) continue;
      auto model = models_[static_cast<size_t>(row.index)].raw.clone();
      auto* data = model.getDynamicObject();
      for (auto key : {"dynamicDrive", "dynamicChannel", "dynamicLabels", "dynamicValues"})
        data->removeProperty(key);
      if (channels_.isOn(0)) data->setProperty("dynamicChannel", row.channel.text().trim());
      if (result.isEmpty() && drive_.isVisible() && drive_.isOn(1)) data->setProperty("dynamicDrive", true);
      if (manual) {
        auto* values = new juce::DynamicObject();
        for (int a = 0; a < kAxes; ++a)
          if (row.values[a] >= 0) values->setProperty(capturegrid::ids[a], static_cast<double>(row.values[a]));
        data->setProperty("dynamicValues", juce::var(values));
        if (result.isEmpty() && captions_ != defaults_) {
          auto* labels = new juce::DynamicObject();
          for (int a = 0; a < kAxes; ++a)
            if (captions_[a] != defaults_[a]) labels->setProperty(capturegrid::ids[a], captions_[a]);
          data->setProperty("dynamicLabels", juce::var(labels));
        }
      }
      result.add(model);
    }
    return result;
  }

  void resized() override {
    mode_.setTopLeftPosition(kInset, 16);
    channels_.setTopLeftPosition(mode_.getRight() + 12, 16);
    drive_.setTopLeftPosition(channels_.getRight() + 12, 16);
    for (int a = 0; a < kAxes; ++a) labels_[a].setBounds(cell(a).reduced(3, 1));
    const int pickEnd = cell(0).getX() - (channels_.isOn(0) ? kChannelWidth + 6 : 6);
    for (int i = 0; i < kCaptures; ++i) {
      auto& row = rows_[i];
      row.pick.setBounds(kInset + 18, kFirstRow + i * kRowHeight, pickEnd - kInset - 18, kRowHeight - 4);
      row.channel.setBounds(pickEnd + 6, row.pick.getY(), kChannelWidth - 6, kRowHeight - 4);
      for (int a = 0; a < kAxes; ++a)
        row.fields[a].setBounds(cell(a).withY(row.pick.getY()).reduced(3, 0));
    }
  }

  void paint(juce::Graphics& g) override {
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(13));
    const int left = (drive_.isVisible() ? drive_ : channels_).getRight() + 14;
    const char* hint = drive_.isVisible() ? (manual ? "Enter settings from 0 to 10." : "Check the detected settings.")
                       : manual ? "Rename knobs and enter settings from 0 to 10."
                       : channels_.isOn(0) ? "Repeat a channel name to blend its captures."
                                           : "Check the settings read from capture names.";
    g.drawText(hint, left, 11, getWidth() - left - 206, 30, juce::Justification::centredLeft);
    g.setColour(theme::kMuted);
    g.setFont(Fonts::mono(11));
    g.drawText("CAPTURE", kInset + 28, 41, 110, 22, juce::Justification::centredLeft);
    if (channels_.isOn(0))
      g.drawText("CHANNEL", cell(0).getX() - kChannelWidth + 6, 41, kChannelWidth - 12, 22,
                 juce::Justification::centredLeft);
    for (int i = 0; i < kCaptures; ++i)
      if (rows_[i].index >= 0)
        g.drawText(juce::String(i + 1), kInset, rows_[i].pick.getY(), 12, kRowHeight - 4, juce::Justification::centred);
    if (manual) return;
    for (int a = 0; a < kAxes; ++a) {
      const auto column = cell(a);
      if (!std::any_of(rows_.begin(), rows_.end(), [a](const Row& row) {
            return row.index >= 0 && row.detected[a] >= 0;
          })) continue;
      g.setColour(theme::kMuted);
      g.setFont(Fonts::sans(12));
      g.drawText(captions_[a], column, juce::Justification::centred);
      g.setFont(Fonts::mono(13));
      int globalRow = 0;
      for (const auto& row : rows_) {
        if (row.index < 0) continue;
        const int group = valid() ? bank_.groupFor(globalRow) : -1;
        const bool active = group >= 0 && bank_.channels[group].grid.active[a];
        ++globalRow;
        g.setColour(active ? theme::kBrandYellow : theme::kWhite);
        g.drawText(dialText(row.detected[a]), column.withY(row.pick.getY()), juce::Justification::centred);
      }
    }
  }

private:
  struct Row {
    SelectField pick;
    TextField channel;
    int index = -1;
    capturegrid::Settings detected = capturegrid::unknown(), values = capturegrid::unknown();
    std::array<TextField, kAxes> fields;
  };

  juce::Rectangle<int> cell(int axis) const {
    return {getWidth() - kInset - (kAxes - axis) * kCellWidth, 41, kCellWidth, kRowHeight - 4};
  }

  // Only switch between suggestions while the selection is untouched.
  // Never replace a saved bank or discard the player's entries.
  void propose() {
    const int anchor = rows_.front().index;
    const auto proposed = channels_.isOn(0) ? capturegrid::selectChannels(names_, anchor)
                                            : capturegrid::select(names_, anchor);
    if (channels_.isOn(0) && proposed.empty()) return;
    if (!modeChosen_) manual = proposed.empty();
    int row = 1;
    for (const int index : proposed)
      if (index != anchor && row < kCaptures) select(row++, index);
    while (row < kCaptures) select(row++, -1);
  }

  void select(int i, int index, const juce::var& saved = {}) {
    auto& row = rows_[i];
    row.index = index;
    if (index < 0) return;
    const auto& name = names_[static_cast<size_t>(index)];
    const auto detected = capturegrid::detect(name);
    row.detected = detected.ambiguous ? capturegrid::unknown() : detected.values;
    row.channel.setText(saved.hasProperty("dynamicChannel") ? saved["dynamicChannel"].toString()
                                                           : juce::String(capturegrid::channelName(name)));
    const auto& values = saved["dynamicValues"];
    for (int a = 0; a < kAxes; ++a) {
      auto value = values.isObject() ? static_cast<float>(var_reader::num(values, capturegrid::ids[a], -1))
                                     : row.detected[a];
      row.fields[a].setText(dialText(value));
    }
  }

  void refresh() {
    mode_.select(manual ? 1 : 0);
    std::vector<std::string> selected;
    for (const auto& row : rows_)
      if (row.index >= 0) selected.push_back(names_[static_cast<size_t>(row.index)]);
    const auto inferred = capturegrid::controlLabels(selected);
    for (int a = 0; a < kAxes; ++a) {
      auto& label = labels_[a];
      if (label.text().isEmpty() || label.text() == defaults_[a]) label.setText(juce::String(inferred[a]));
      defaults_[a] = juce::String(inferred[a]);
      label.setVisible(manual);
    }
    bool addedEmpty = false;
    for (auto& row : rows_) {
      std::vector<SelectField::Option> options;
      const bool anchor = &row == &rows_.front();
      const bool populated = row.index >= 0;
      if (!anchor && populated) options.push_back({"-1", "Remove capture", {}});
      for (size_t j = 0; j < models_.size(); ++j) {
        const int index = static_cast<int>(j);
        if (row.index != index && (anchor || std::any_of(rows_.begin(), rows_.end(), [index](const Row& r) {
              return r.index == index;
            }))) continue;
        options.push_back({juce::String(index), models_[j].name, {}});
      }
      const bool visible = populated || (!addedEmpty && !options.empty());
      if (!populated && visible) addedEmpty = true;
      row.pick.setVisible(visible);
      if (visible) {
        row.pick.setOptions(std::move(options));
        row.pick.setValue(populated ? std::optional(juce::String(row.index)) : std::nullopt);
        row.pick.setHelpText(populated ? models_[static_cast<size_t>(row.index)].name
                                       : juce::String("Choose another capture from this pack."));
        juce::StringArray settings;
        if (populated && !manual)
          for (int a = 0; a < kAxes; ++a)
            if (row.detected[a] >= 0)
              settings.add(defaults_[a] + " " + dialText(row.detected[a]));
        row.pick.setDescription(settings.joinIntoString(", "));
      }
      row.channel.setVisible(channels_.isOn(0) && populated);
      for (auto& field : row.fields) field.setVisible(manual && populated);
    }
    if (getWidth() > 0) resized();
    validate();
  }

  juce::String checkBank() {
    if (rows_[0].index < 0) return "The current capture is missing from this pack.";
    for (int a = 0; a < kAxes; ++a) {
      captions_[a] = manual ? labels_[a].text().trim() : defaults_[a];
      if (!manual) continue;
      if (captions_[a].isEmpty() || captions_[a].length() > 12)
        return "Use 1 to 12 characters for each knob name.";
      for (int b = 0; b < a; ++b)
        if (captions_[a].equalsIgnoreCase(captions_[b])) return "Use a different name for each knob.";
      for (auto& row : rows_) row.fields[a].setAccessibleLabel(row.pick.getName() + " " + captions_[a]);
    }
    std::vector<std::string> channels;
    std::vector<capturegrid::Capture> captures;
    for (auto& row : rows_) {
      if (row.index < 0) continue;
      const auto channel = channels_.isOn(0) ? row.channel.text().trim() : juce::String();
      if (channels_.isOn(0) && (channel.isEmpty() || channel.length() > 16))
        return "Use 1 to 16 characters for each channel name.";
      channels.push_back(channel.toStdString());
      row.values = capturegrid::unknown();
      if (manual) {
        for (int a = 0; a < kAxes; ++a)
          if (!parseSetting(row.fields[a].text(), row.values[a])) return "Each setting must be a number from 0 to 10.";
      }
      captures.push_back({names_[static_cast<size_t>(row.index)], row.values});
    }
    bank_ = capturegrid::buildBank(captures, channels, manual);
    return bank_.valid() ? juce::String() : juce::String(bank_.error);
  }

  void validate() {
    const auto previousError = error_;
    error_ = checkBank();
    drive_.setVisible(valid() && !channels_.isOn(0) && bank_.channels[0].grid.gainSweep() &&
                      (captions_[0].equalsIgnoreCase("Gain") || captions_[0].equalsIgnoreCase("Drive")));
    repaint();
    if (isShowing() && !valid() && previousError != error_) help::announce(error_);
    if (changed) changed();
  }

  const std::vector<Model>& models_;
  std::vector<std::string> names_;
  bool suggestChannels_ = false, modeChosen_ = false;
  capturegrid::Bank bank_;
  juce::String error_;
  std::array<juce::String, kAxes> defaults_, captions_;
  std::array<TextField, kAxes> labels_;
  SegmentedText mode_;
  SegmentedText channels_{{{"CHANNELS", "Channels: name each channel. Repeat a name to blend its captures.", nullptr, 0}},
                          SegmentedText::armed()};
  SegmentedText drive_{{{"BLEND", "Blend: mix the original capture outputs.", nullptr, 0},
                        {"MATCH DRIVE", "Match drive: measure how each model saturates. Blend if uncertain.", nullptr, 0}},
                       SegmentedText::selection()};
  std::array<Row, kCaptures> rows_;
};

struct DynamicAmpView::Dial {
  explicit Dial(const DynamicAmpState::Axis& axis)
      : id(axis.id), scale(scales::linear(axis.low * 10, axis.high * 10, {}, 2)) {
    Knob::Options options;
    options.label = axis.label;
    options.labelBright = true;
    options.scale = &scale;
    knob = std::make_unique<Knob>(options);
    knob->setHelpText("Amp " + axis.label + ": blend across the captured range. Enter to type a setting.");
  }
  juce::String id;
  KnobScale scale;
  std::unique_ptr<Knob> knob;
};

DynamicAmpView::DynamicAmpView(Services& services, const ChainItem& block, std::vector<Model> models)
    : services_(services), blockId_(block.blockId), activeId_(block.activeModelId), local_(block.tone.local),
      title_(block.tone.title), models_(std::move(models)) {
  addChildComponent(channel_);
  channel_.setHelpText("Channel: switch between the configured capture groups.");
  channel_.onChange = [this](const juce::String& value) {
    if (editing_ || state_.loading || state_.unavailable || value.getIntValue() == state_.channel) return;
    error_.clear();
    if (!services_.chain.setDynamicAmpChannel(blockId_, value.getIntValue())) {
      error_ = "Could not switch channels.";
      help::announce(error_);
      repaint();
    }
  };
  for (auto* button : {&edit_, &retry_, &off_, &apply_, &cancel_}) {
    button->setMetrics(PillButton::kOutline);
    addChildComponent(*button);
  }
  edit_.onClick = [this] {
    const bool keyboard = edit_.hasKeyboardFocus(false);
    beginEdit();
    if (keyboard) focusContent();
  };
  retry_.setTitle("Retry Dynamic Amp");
  retry_.setHelpText("Retry Dynamic Amp: reload the saved captures and dial settings.");
  retry_.onClick = [this] {
    focusOnLoad_ = retry_.hasKeyboardFocus(false);
    // Resubmitting the model list would reset all dials to the anchor.
    services_.modelLoads.retry(blockId_);
  };
  off_.onClick = [this] {
    const bool keyboard = off_.hasKeyboardFocus(false);
    if (!services_.chain.setDynamicAmp(blockId_, juce::Array<juce::var>(), {})) {
      error_ = "Could not turn off Dynamic Amp.";
      help::announce(error_);
      repaint();
    } else if (keyboard) {
      focusContent();
    }
  };
  cancel_.onClick = [this] {
    const bool keyboard = cancel_.hasKeyboardFocus(false);
    editing_ = false;
    updateView();
    if (keyboard) focusContent();
  };
  apply_.onClick = [this] { apply(); };
  apply_.setHelpText("Use the same amp or pedal and recording setup. More captures use more CPU.");
}

DynamicAmpView::~DynamicAmpView() = default;

void DynamicAmpView::sync(const DynamicAmpState& state, bool available, const std::vector<Model>& catalog) {
  const bool finished = !state.loading && (applying_ || state_.loading || !state_.enabled);
  if (!state.loading) applying_ = false;
  const bool catalogReady = !local_ && available && !available_;
  available_ = available;
  if (catalogReady) models_ = catalog;
  if (state.error != state_.error || state.loading) {
    error_ = state.error;
    if (isShowing()) help::announce(error_);
  }
  if (state.channels != state_.channels) {
    std::vector<SelectField::Option> options;
    for (const auto& channel : state.channels)
      options.push_back({juce::String(static_cast<int>(options.size())), channel, {}});
    channel_.setOptions(std::move(options));
  }
  if (!state.channels.empty()) channel_.setValue(juce::String(state.channel));
  // Two channels may have identical controls, but the previous knob can
  // still own its value briefly after a wheel gesture.
  if (state.channel != state_.channel) dials_.clear();
  state_ = state;
  // A catalog refresh can reopen Setup after Undo replaced the live bank.
  // Keep the hidden knobs in sync too. Cancel reveals them without another sync.
  syncDials();
  if (state.unavailable || (state.enabled && finished && state.error.isEmpty())) editing_ = false;
  if ((!state.enabled && !editing_) || (editing_ && catalogReady)) {
    beginEdit();
  } else {
    updateView();
  }
  if (focusOnLoad_ && !state.loading && !authorizing_) {
    focusOnLoad_ = false;
    if (isShowing()) focusContent();
  }
}

void DynamicAmpView::beginEdit() {
  editing_ = true;
  setup_ = std::make_unique<Setup>(models_, activeId_, state_);
  setup_->changed = [this] {
    error_.clear();
    updateView();
  };
  addAndMakeVisible(*setup_, 0);
  updateView();
}

void DynamicAmpView::apply() {
  if (!setup_ || !setup_->valid() || state_.loading || authorizing_ || !available_) return;
  focusOnLoad_ = apply_.hasKeyboardFocus(false);
  error_.clear();
  auto submit = authScope_.wrap([this, models = setup_->payload(), manual = setup_->manual](const juce::String& error) {
    authorizing_ = false;
    if (error.isNotEmpty() || !available_) {
      error_ = "Sign in to load these captures.";
    } else {
      applying_ = true;
      if (!services_.chain.setDynamicAmp(blockId_, models, manual ? "custom" : "")) {
        applying_ = false;
        if (error_.isEmpty()) error_ = "Could not load these captures. Check the selection and try again.";
      }
    }
    if (error_.isNotEmpty()) {
      focusOnLoad_ = false;
      help::announce(error_);
    }
    updateView();
  });
  if (local_) {
    submit(juce::String());
  } else {
    authorizing_ = true;
    updateView();
    services_.session.ensureNativeAuth(std::move(submit));
  }
}

void DynamicAmpView::syncDials() {
  // A parameter echo must never replace a knob in the middle of a gesture.
  const auto& axes = state_.axes;
  const bool rebuild = axes.size() != dials_.size() ||
      !std::equal(axes.begin(), axes.end(), dials_.begin(), [](const auto& axis, const auto& dial) {
        return axis.id == dial->id && axis.label == dial->knob->getTitle();
      });
  if (rebuild) dials_.clear();
  for (size_t i = 0; i < axes.size(); ++i) {
    const auto& axis = axes[i];
    if (rebuild) {
      auto dial = std::make_unique<Dial>(axis);
      dial->knob->onChange = [this, id = axis.id, channel = state_.channel](float v) {
        if (state_.unavailable || state_.loading) return;
        services_.chain.setDynamicAmpAxis(blockId_, id, v, channel);
        updateFeedback();
        repaint();
      };
      addChildComponent(*dial->knob);
      dials_.push_back(std::move(dial));
    }
    auto& dial = *dials_[i];
    dial.scale = scales::linear(axis.low * 10, axis.high * 10, {}, 2);
    dial.knob->setValue(static_cast<float>(axis.value));
  }
}

void DynamicAmpView::updateFeedback() {
  positionLabel_.clear();
  checkLabel_.clear();
  if (channel_.isVisible() && channel_.isEnabled() && dials_.empty()) {
    positionLabel_ = "Single capture";
    for (const auto& model : state_.models)
      if (model.raw["dynamicChannel"].toString().equalsIgnoreCase(channel_.selectedLabel())) {
        checkLabel_ = model.name;
        break;
      }
  } else if (!editing_ && !state_.unavailable && !state_.loading && !dials_.empty()) {
    // Every dial must point to the same row. A model may itself be fitted.
    positionLabel_ = "Estimated between captures";
    for (size_t row = 0; row < state_.axes.front().stops.size(); ++row) {
      size_t a = 0;
      for (; a < dials_.size(); ++a) {
        const auto& stops = state_.axes[a].stops;
        if (row >= stops.size() || std::abs(stops[row] - dials_[a]->knob->value()) > 1e-6) break;
      }
      if (a == dials_.size()) {
        positionLabel_ = "At model position";
        break;
      }
    }
    if (state_.blendSetting >= 0 && state_.axes.size() == 1)
      checkLabel_ = "Blend check at " + state_.axes.front().label + " " + dialText(static_cast<float>(state_.blendSetting)) +
                    "   /   Worst probe error " + juce::String(state_.blendError * 100, 1) + "% RMS";
  }
  edit_.setDescription(checkLabel_.isEmpty() ? positionLabel_ : positionLabel_ + ". " + checkLabel_);
}

void DynamicAmpView::updateView() {
  const bool busy = state_.loading || authorizing_;
  const bool showChannels = !editing_ && state_.enabled && !state_.unavailable && state_.channels.size() > 1;
  if (!showChannels && channel_.isOpen()) channel_.close();
  channel_.setVisible(showChannels);
  channel_.setDisabled(busy);
  channel_.setEnabled(!busy);
  retry_.setVisible(!editing_ && state_.unavailable);
  retry_.setEnabled(!busy);
  edit_.setVisible(!editing_ && !state_.unavailable);
  edit_.setEnabled(!busy && available_);
  off_.setVisible(!editing_);
  off_.setEnabled(!busy);
  cancel_.setVisible(editing_ && state_.enabled);
  cancel_.setEnabled(!busy);
  apply_.setVisible(editing_);
  if (setup_) {
    setup_->setVisible(editing_);
    setup_->setEnabled(!busy && available_);
    apply_.setEnabled(!busy && available_ && setup_->valid());
    apply_.setDescription(setup_->guidance());
    const juce::String label = busy ? "Loading" : state_.enabled ? "Apply" : "Enable";
    if (apply_.getButtonText() != label) {
      apply_.setLabel(label);
      apply_.setName(label);
    }
  }
  for (auto& dial : dials_) {
    const bool ready = !busy && !state_.unavailable;
    dial->knob->setVisible(!editing_ && state_.enabled);
    dial->knob->setEnabled(ready);
    dial->knob->setInterceptsMouseClicks(ready, ready);
    dial->knob->setAlpha(ready ? 1.0f : theme::kDisabledOpacity);
  }
  updateFeedback();
  resized();
  repaint();
}

void DynamicAmpView::focusContent() {
  if (editing_ && setup_) {
    a11y::focusFirst(*setup_);
  } else if (retry_.isVisible() && retry_.isEnabled()) {
    retry_.grabKeyboardFocus();
  } else if (channel_.isVisible() && channel_.isEnabled()) {
    channel_.grabKeyboardFocus();
  } else if (!dials_.empty() && dials_.front()->knob->isEnabled()) {
    dials_.front()->knob->grabKeyboardFocus();
  }
}

void DynamicAmpView::resized() {
  if (setup_) setup_->setBounds(getLocalBounds().withTrimmedBottom(32));
  int right = getWidth() - kInset;
  for (auto* button : {&off_, &retry_, &edit_, &apply_, &cancel_}) {
    if (!button->isVisible()) continue;
    right -= button->getWidth();
    button->setTopLeftPosition(right, 26 - button->getHeight() / 2);
    right -= 10;
  }
  if (channel_.isVisible()) channel_.setBounds(right - 192, 11, 192, 30);
  const int count = static_cast<int>(dials_.size());
  const int pitch = std::min(140, (getWidth() - 2 * kInset) / std::max(count, 1));
  int x = (getWidth() - count * pitch) / 2;
  for (auto& dial : dials_) {
    dial->knob->setBounds(x, 94, pitch, Knob::heightFor(theme::kKnobSizePrimary));
    x += pitch;
  }
}

void DynamicAmpView::paint(juce::Graphics& g) {
  if (!editing_) {
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(16, true));
    const int titleWidth = channel_.isVisible() ? channel_.getX() - kInset - 88 : getWidth() - 290;
    g.drawText(title_, kInset, 11, titleWidth, 30, juce::Justification::centredLeft);
    if (channel_.isVisible()) {
      g.setFont(Fonts::mono(11));
      g.setColour(theme::kMuted);
      g.drawText("CHANNEL", channel_.getX() - 72, 11, 62, 30, juce::Justification::centredRight);
    }
    const bool single = channel_.isVisible() && dials_.empty();
    g.setColour(theme::kBorder);
    g.fillRect(kInset, 52, getWidth() - 2 * kInset, 1);
    g.setFont(Fonts::sans(14, true));
    g.setColour(theme::kWhite);
    g.drawText(positionLabel_, kInset, single ? 118 : 59, getWidth() - 2 * kInset, 24, juce::Justification::centred);
    g.setFont(Fonts::sans(13));
    g.setColour(theme::kMuted);
    g.drawText(checkLabel_, kInset, single ? 146 : 217, getWidth() - 2 * kInset, 20, juce::Justification::centred);
    g.setFont(Fonts::mono(13));
    for (size_t i = 0; i < dials_.size(); ++i) {
      const auto& dial = dials_[i];
      const auto x = dial->knob->getX(), width = dial->knob->getWidth();
      const auto& stops = state_.axes[i].stops;
      if (dial->knob->isEnabled() && !stops.empty()) {
        const float span = static_cast<float>(theme::kKnobSizePrimary);
        const float left = x + (width - span) / 2;
        g.setColour(theme::kBorder);
        g.fillRect(left, 208.0f, span, 1.0f);
        g.setColour(theme::kWhite);
        for (auto stop : stops)
          g.fillEllipse(left + static_cast<float>(stop) * span - 2, 206.5f, 4, 4);
        g.setColour(theme::kBrandYellow);
        g.fillEllipse(left + dial->knob->value() * span - 3, 205.5f, 6, 6);
      }
      g.setColour(dial->knob->isEnabled() ? theme::kBrandYellow : theme::kMuted);
      g.drawText(dial->scale.format(dial->knob->value()), x, 185, width, 18, juce::Justification::centred);
    }
  }

  juce::String status;
  if (state_.loading || authorizing_)
    status = "Loading captures...";
  else if (state_.unavailable)
    status = "Your dial settings are saved. " + (error_.isEmpty() ? juce::String("Captures unavailable.") : error_);
  else if (error_.isNotEmpty())
    status = error_;
  else if (editing_ && !available_)
    status = "Load the full model list to edit these captures.";
  else if (editing_ && setup_)
    status = apply_.getDescription();
  else if (channel_.isVisible() && dials_.empty())
    status = "Add another capture to this channel to blend settings.";
  else {
    status = juce::String(static_cast<int>(state_.models.size())) + " captures";
    if (channel_.isVisible()) status += " in " + juce::String(static_cast<int>(state_.channels.size())) + " channels";
    status += ". ";
    if (!state_.rectangular) status += "Some combinations are missing. ";
    if (state_.driveMatched) status += "Drive matched where the captures agree. Other intervals use Blend.";
    else if (!state_.models.empty() && static_cast<bool>(state_.models[0].raw["dynamicDrive"]))
      status += "No reliable drive match. Using Blend.";
    else status += "Each knob spans its recorded range.";
  }
  g.setFont(Fonts::sans(13));
  g.setColour(error_.isNotEmpty() ? theme::kBrandYellow : theme::kMuted);
  g.drawText(status, kInset, 239, getWidth() - kInset * 2, 24, juce::Justification::centredLeft);
}

}  // namespace t3k::ui
