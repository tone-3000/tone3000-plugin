#include "MidiExpressionPanel.h"

#include "core/Help.h"
#include "core/MidiCatalog.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

MidiExpressionPanel::MidiExpressionPanel(MidiMapStore& store) : store_(store) {
  store_.addListener(this);
  auto field = [this](TextField& input, const juce::String& label, const juce::String& placeholder) {
    input.setName(label);
    input.setAccessibleLabel(label);
    input.setPlaceholder(placeholder);
    input.setFont(Fonts::mono(13));
    input.setJustification(juce::Justification::centred);
    input.setPadding(5, 6, 6);
    input.onEnter = [this] { apply(); };
    input.onEscape = [this] { dismiss(); };
    addAndMakeVisible(input);
  };
  field(cc_, "Controller number", "CC #");
  field(start_, "Value at CC 0 in percent", "0");
  field(end_, "Value at CC 127 in percent", "100");
  for (auto* b : {&learn_, &reverse_, &apply_, &remove_, &group_}) addAndMakeVisible(*b);

  learn_.onClick = [this] {
    if (listening_) {
      stopListening();
      return;
    }
    listening_ = true;
    store_.startLearn(target_);
    timeout_.start(10000, [this] { stopListening(); });
  };
  reverse_.onClick = [this] {
    const auto value = start_.text();
    start_.setText(end_.text());
    end_.setText(value);
  };
  apply_.onClick = [this] { apply(); };
  remove_.onClick = [this] {
    dismiss();
    store_.removeMapping(target_);
  };
  onDismiss = [this] { stopListening(); };
}

MidiExpressionPanel::~MidiExpressionPanel() {
  store_.removeListener(this);
  stopListening();
}

bool MidiExpressionPanel::available(const juce::String& target) const {
  if (!store_.advanced() || target.isEmpty()) return false;
  const auto* control = midi::targetById(target);
  return control != nullptr && control->kind == midi::TargetKind::continuous;
}

bool MidiExpressionPanel::showFor(juce::Component& anchor, const juce::String& target,
                                  std::function<void()> groupAction) {
  if (!available(target)) return false;
  if (isOpen()) dismiss();
  target_ = target;
  title_ = midi::targetById(target)->name;
  setTitle("MIDI expression for " + title_);
  group_.setVisible(static_cast<bool>(groupAction));
  group_.onClick = [this, action = std::move(groupAction)] {
    dismiss();
    if (action) action();
  };
  setSize(304, group_.isVisible() ? 274 : 228);
  sync();
  openAt(anchor, {anchor.getWidth() + 8, (anchor.getHeight() - getHeight()) / 2});
  return true;
}

void MidiExpressionPanel::stopListening() {
  timeout_.cancel();
  if (listening_ && store_.state() && store_.state()->learnTargetId == target_)
    store_.cancelLearn();
  listening_ = false;
}

void MidiExpressionPanel::midiMapChanged() {
  if (!isOpen()) return;
  if (!store_.advanced()) {
    dismiss();
    return;
  }
  // An echo of a store write must not overwrite an in-progress typed draft.
  if (!listening_) return;
  const bool armed = store_.state()->learnTargetId == target_;
  if (!armed) {
    timeout_.cancel();
    listening_ = false;
    sync();
    return;
  }
  learn_.setLabel("Cancel");
  learn_.setTitle("Cancel MIDI Learn");
  status("Listening for a CC or note...", true);
}

void MidiExpressionPanel::sync() {
  const auto* mapping = store_.state()->mappingFor(target_);
  const bool cc = mapping != nullptr && mapping->source == MidiSource::cc;
  cc_.setText(cc ? juce::String(mapping->number) : juce::String());
  start_.setText(juce::String(cc ? mapping->start : 0));
  end_.setText(juce::String(cc ? mapping->end : 100));
  remove_.setVisible(mapping != nullptr);
  learn_.setLabel("MIDI Learn");
  learn_.setTitle("MIDI Learn");
  if (mapping == nullptr)
    status("Learn a control or enter a CC number.", false);
  else if (!cc)
    status(midi::sourceLabel(*mapping) + " toggles this control.", false);
  else {
    int others = 0;
    for (const auto& m : store_.state()->mappings)
      if (m.targetId != target_ && m.source == MidiSource::cc && m.number == mapping->number) ++others;
    status(midi::sourceLabel(*mapping) + (others == 0 ? juce::String(" assigned")
                                                     : " shared with " + juce::String(others) +
                                                           (others == 1 ? " other control" : " other controls")), false);
  }
}

void MidiExpressionPanel::apply() {
  auto valid = [](const juce::String& text, int limit) {
    return text.isNotEmpty() && text.length() <= 3 && text.containsOnly("0123456789") &&
           text.getIntValue() <= limit;
  };
  if (!valid(cc_.text(), 127) || !valid(start_.text(), 100) || !valid(end_.text(), 100)) {
    status("Enter CC 0-127 and values from 0 to 100%.", true);
    return;
  }
  if (store_.setExpression(target_, cc_.text().getIntValue(), start_.text().getIntValue(),
                           end_.text().getIntValue())) dismiss();
}

void MidiExpressionPanel::status(juce::String message, bool highlight) {
  message_ = std::move(message);
  highlight_ = highlight;
  setDescription(message_);
  if (isOpen()) help::announce(message_);
  repaint();
}

void MidiExpressionPanel::paint(juce::Graphics& g) {
  paint::fill(g, getLocalBounds().toFloat(), theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, getLocalBounds().toFloat(), theme::kPanelCorner, theme::kBorder);
  paint::text(g, title_, {16, 12, 144, 22}, Fonts::sans(15, true), theme::kWhite);
  paint::text(g, "MIDI EXPRESSION", {160, 12, 128, 22}, Fonts::mono(11), theme::kMuted,
              juce::Justification::centredRight);
  paint::text(g, message_, {16, 35, 272, 19}, Fonts::sans(12), highlight_ ? theme::kBrandYellow : theme::kMuted);
  auto label = [&](int x, const juce::String& text) {
    paint::text(g, text, {x, 65, 84, 16}, Fonts::sans(12), theme::kWhite, juce::Justification::centred);
  };
  label(16, "CC number");
  label(110, "Start (%)");
  label(204, "End (%)");
}

void MidiExpressionPanel::resized() {
  cc_.setBounds(16, 86, 84, 32);
  start_.setBounds(110, 86, 84, 32);
  end_.setBounds(204, 86, 84, 32);
  learn_.setBounds(16, 128, 131, 34);
  reverse_.setBounds(157, 128, 131, 34);
  remove_.setBounds(16, 178, 100, 34);
  apply_.setBounds(157, 178, 131, 34);
  group_.setBounds(16, 224, 272, 34);
}

}  // namespace t3k::ui
