#include "DynamicAmpView.h"

#include <algorithm>
#include <array>

#include "../../../include/CaptureGrid.h"
#include "core/Fonts.h"
#include "core/Theme.h"
#include "model/VarReader.h"
#include "widgets/Accessible.h"
#include "widgets/Knob.h"
#include "widgets/SegmentedText.h"
#include "widgets/TextField.h"
#include "widgets/form/SelectField.h"

namespace t3k::ui {

namespace {
constexpr int kInset = 16, kRowHeight = 29, kFirstRow = 64, kCellWidth = 62;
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
    addChildComponent(drive_);
    const bool match = state.enabled && !state.models.empty() && static_cast<bool>(state.models[0].raw["dynamicDrive"]);
    drive_.select(match ? 1 : 0);
    drive_.onCellClick = [this](int i) {
      drive_.select(i);
      if (changed) changed();
    };
    mode_.onCellClick = [this](int i) {
      manual = i == 1;
      refresh();
    };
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
        select(i, value.getIntValue());
        refresh();
      };
      addChildComponent(row.pick);
      for (int a = 0; a < kAxes; ++a) {
        auto& field = row.fields[a];
        field.setAccessibleLabel(name + " " + capturegrid::labels[a]);
        field.setFont(Fonts::mono(13));
        field.setCornerRadius(5);
        field.setPadding(1, 3, 3);
        field.setJustification(juce::Justification::centred);
        field.onChange = [this](const juce::String&) { validate(); };
        addChildComponent(field);
      }
    }

    std::vector<std::string> names;
    int anchor = -1;
    for (const auto& model : models) {
      if (model.id == active) anchor = static_cast<int>(names.size());
      names.push_back(model.name.toStdString());
    }
    if (anchor >= 0) {
      select(0, anchor);
      int row = 1;
      if (state.enabled) {
        manual = state.manualAxis.isNotEmpty();
        for (const auto& saved : state.models) {
          auto found = std::find_if(models.begin(), models.end(), [&](const Model& m) { return m.id == saved.id; });
          if (found == models.end()) continue;
          const int index = static_cast<int>(found - models.begin());
          if (index != anchor && row >= kCaptures) continue;
          select(index == anchor ? 0 : row++, index, saved.raw["dynamicValues"]);
        }
      } else {
        const auto proposed = capturegrid::select(names, anchor);
        for (const int index : proposed)
          if (index != anchor) select(row++, index);
        manual = proposed.empty();
      }
    }
    refresh();
  }

  std::function<void()> changed;
  bool manual = false;
  capturegrid::Grid grid;

  juce::String guidance() const {
    if (!grid.valid()) return grid.error;
    const auto next = capturegrid::suggest(grid);
    if (next.row < 0) return "Keep the same amp, channel and recording setup.";
    const juce::String dial = capturegrid::labels[next.axis];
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
      model.getDynamicObject()->removeProperty("dynamicDrive");
      if (result.isEmpty() && grid.gainSweep() && drive_.isOn(1))
        model.getDynamicObject()->setProperty("dynamicDrive", true);
      if (manual) {
        auto* values = new juce::DynamicObject();
        const auto& settings = grid.values[result.size()];
        for (int a = 0; a < kAxes; ++a)
          if (settings[a] >= 0) values->setProperty(capturegrid::ids[a], static_cast<double>(settings[a]));
        model.getDynamicObject()->setProperty("dynamicValues", juce::var(values));
      }
      result.add(model);
    }
    return result;
  }

  void resized() override {
    mode_.setTopLeftPosition(kInset, 16);
    drive_.setTopLeftPosition(mode_.getRight() + 16, 16);
    for (int i = 0; i < kCaptures; ++i) {
      auto& row = rows_[i];
      row.pick.setBounds(kInset + 18, kFirstRow + i * kRowHeight, cell(0).getX() - kInset - 28, kRowHeight - 4);
      for (int a = 0; a < kAxes; ++a)
        row.fields[a].setBounds(cell(a).withY(row.pick.getY()).reduced(3, 0));
    }
  }

  void paint(juce::Graphics& g) override {
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(13));
    if (drive_.isVisible())
      g.drawText(manual ? "Enter Gain from 0 to 10." : "Check the Gain settings.",
                 drive_.getRight() + 12, 11, 195, 30, juce::Justification::centredLeft);
    else
      g.drawText(manual ? "Enter settings from 0 to 10. Leave unknown controls blank."
                      : "Check the dial settings detected in the capture names.",
               mode_.getRight() + 16, 11, 405, 30, juce::Justification::centredLeft);
    g.setColour(theme::kMuted);
    g.setFont(Fonts::mono(11));
    g.drawText("CAPTURE", kInset + 28, 41, 190, 22, juce::Justification::centredLeft);
    for (int i = 0; i < kCaptures; ++i)
      if (rows_[i].index >= 0)
        g.drawText(juce::String(i + 1), kInset, rows_[i].pick.getY(), 12, kRowHeight - 4, juce::Justification::centred);
    for (int a = 0; a < kAxes; ++a) {
      const auto column = cell(a);
      if (!manual && !std::any_of(rows_.begin(), rows_.end(), [a](const Row& row) {
            return row.index >= 0 && row.detected[a] >= 0;
          })) continue;
      g.setColour(theme::kMuted);
      g.setFont(Fonts::sans(12));
      g.drawText(capturegrid::labels[a], column, juce::Justification::centred);
      if (manual) continue;
      g.setColour(grid.active[a] ? theme::kBrandYellow : theme::kWhite);
      g.setFont(Fonts::mono(13));
      for (const auto& row : rows_)
        if (row.index >= 0)
          g.drawText(dialText(row.detected[a]), column.withY(row.pick.getY()), juce::Justification::centred);
    }
  }

private:
  struct Row {
    SelectField pick;
    int index = -1;
    capturegrid::Settings detected = capturegrid::unknown();
    std::array<TextField, kAxes> fields;
  };

  juce::Rectangle<int> cell(int axis) const {
    return {getWidth() - kInset - (kAxes - axis) * kCellWidth, 40, kCellWidth, kRowHeight - 4};
  }

  void select(int i, int index, const juce::var& saved = {}) {
    auto& row = rows_[i];
    row.index = index;
    if (index < 0) return;
    const auto& model = models_[static_cast<size_t>(index)];
    const auto detected = capturegrid::detect(model.name.toStdString());
    row.detected = detected.ambiguous ? capturegrid::unknown() : detected.values;
    for (int a = 0; a < kAxes; ++a) {
      auto value = saved.isObject() ? static_cast<float>(var_reader::num(saved, capturegrid::ids[a], -1))
                                    : row.detected[a];
      row.fields[a].setText(dialText(value));
    }
  }

  void refresh() {
    mode_.select(manual ? 1 : 0);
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
                                       : juce::String("Choose a capture of the same amp and channel."));
        juce::StringArray settings;
        if (populated && !manual)
          for (int a = 0; a < kAxes; ++a)
            if (row.detected[a] >= 0)
              settings.add(juce::String(capturegrid::labels[a]) + " " + dialText(row.detected[a]));
        row.pick.setDescription(settings.joinIntoString(", "));
      }
      for (auto& field : row.fields) field.setVisible(manual && populated);
    }
    validate();
  }

  void validate() {
    const juce::String previousError = grid.error;
    std::vector<std::string> names;
    std::vector<capturegrid::Capture> captures;
    bool valid = true;
    for (const auto& row : rows_) {
      if (row.index < 0) continue;
      names.push_back(models_[static_cast<size_t>(row.index)].name.toStdString());
      if (!manual) continue;
      auto values = capturegrid::unknown();
      for (int a = 0; a < kAxes; ++a)
        if (!parseSetting(row.fields[a].text(), values[a])) valid = false;
      captures.push_back({names.back(), values});
    }
    if (rows_[0].index < 0)
      grid = capturegrid::invalid("The current capture is missing from this pack.");
    else if (!valid)
      grid = capturegrid::invalid("Each setting must be a number from 0 to 10.");
    else
      grid = manual ? capturegrid::build(captures) : capturegrid::infer(names);
    repaint();
    drive_.setVisible(grid.gainSweep());
    if (isShowing() && !grid.valid() && previousError != grid.error) help::announce(grid.error);
    if (changed) changed();
  }

  const std::vector<Model>& models_;
  SegmentedText mode_;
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
  apply_.setHelpText("Use the same amp, channel and recording setup. More captures use more CPU.");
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
  if (!setup_ || !setup_->grid.valid() || state_.loading || authorizing_ || !available_) return;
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
        return axis.id == dial->id;
      });
  if (rebuild) dials_.clear();
  for (size_t i = 0; i < axes.size(); ++i) {
    const auto& axis = axes[i];
    if (rebuild) {
      auto dial = std::make_unique<Dial>(axis);
      dial->knob->onChange = [this, id = axis.id](float v) {
        if (state_.unavailable || state_.loading) return;
        services_.chain.setDynamicAmpAxis(blockId_, id, v);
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
  if (!editing_ && !state_.unavailable && !state_.loading && !dials_.empty()) {
    // Every dial must point to the same row. A model may itself be fitted.
    positionLabel_ = "Estimated between captures";
    for (size_t row = 0; row < state_.models.size(); ++row) {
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
    apply_.setEnabled(!busy && available_ && setup_->grid.valid());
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
  } else if (!dials_.empty() && dials_.front()->knob->isEnabled()) {
    dials_.front()->knob->grabKeyboardFocus();
  }
}

void DynamicAmpView::resized() {
  if (setup_) setup_->setBounds(getLocalBounds().withTrimmedBottom(36));
  int right = getWidth() - kInset;
  for (auto* button : {&off_, &retry_, &edit_, &apply_, &cancel_}) {
    if (!button->isVisible()) continue;
    right -= button->getWidth();
    button->setTopLeftPosition(right, 26 - button->getHeight() / 2);
    right -= 10;
  }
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
    g.drawText(title_, kInset, 11, getWidth() - 290, 30, juce::Justification::centredLeft);
    g.setColour(theme::kBorder);
    g.fillRect(kInset, 52, getWidth() - 2 * kInset, 1);
    g.setFont(Fonts::sans(14, true));
    g.setColour(theme::kWhite);
    g.drawText(positionLabel_, kInset, 59, getWidth() - 2 * kInset, 24, juce::Justification::centred);
    g.setFont(Fonts::sans(13));
    g.setColour(theme::kMuted);
    g.drawText(checkLabel_, kInset, 217, getWidth() - 2 * kInset, 20, juce::Justification::centred);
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
  else {
    status = juce::String(static_cast<int>(state_.models.size())) + " captures. ";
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
