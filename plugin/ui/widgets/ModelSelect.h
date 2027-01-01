// Model picker (ModelSelect.tsx): a rounded track with ‹ name › stepper
// buttons, a hairline divider and the "n/N" folder tally; clicking the name
// opens the option list *above* the track (the picker sits at the card's
// bottom edge). The list lands scrolled to the active row, shows at most
// five rows before scrolling (rows fade out under its edges), and appends a
// dots row while the catalog fetch is in flight. The active row carries a
// check. With more than one option the list is headed by a search field,
// styled as the preset browser's, that filters the rows by name, ignoring
// case; it is focused by a click or Tab, never on open. From the field Up
// and Down move a highlight over the rows (the first match once there is a
// query, else the active row) and Enter loads the highlighted one. The
// steppers keep walking the full list.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

namespace t3k::ui {

class ModelSelect : public juce::Component {
public:
  struct Option {
    juce::String id;
    juce::String name;
  };

  static constexpr int kHeight = 36;
  static constexpr int kRowHeight = 41;  // 12px pads + ~17px line
  static constexpr int kMaxVisibleRows = 5;

  ModelSelect();
  ~ModelSelect() override;

  void setOptions(std::vector<Option> options);
  void setValue(const juce::String& id);
  // Catalog total for the "n/N" tally (differs from options.size() until the
  // catalog fetch lands).
  void setTotalCount(int total);
  // The fetch is in flight: dots row in the open list.
  void setLoading(bool loading);
  // Signed out: DISABLED_OPACITY and inert (the owner carries the hint).
  void setDisabledLook(bool disabled);
  // Move `delta` options along, stopping at the ends (the ‹ › steppers, or
  // several MIDI presses at once). Inert whenever the steppers are.
  void step(int delta);

  std::function<void(const juce::String& id)> onChange;
  // The list just opened (retry a failed catalog fetch).
  std::function<void()> onOpen;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class StepButton;
  class Dropdown;

  int currentIndex() const;
  juce::String spokenValue(int index) const;
  void toggleList();
  void dismissAndSelect(const juce::String& id);
  void syncSteppers();
  void syncList();

  std::vector<Option> options_;
  juce::String value_;
  int total_ = 0;
  bool loading_ = false;

  std::unique_ptr<StepButton> prev_, next_;
  std::unique_ptr<juce::Component> trigger_;
  std::unique_ptr<Dropdown> list_;
};

}  // namespace t3k::ui
