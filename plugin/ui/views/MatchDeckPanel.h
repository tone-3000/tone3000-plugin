// The match group's advanced panel (right-click the group; touch-and-hold
// the knob): what the trim is measured against, and the rig it is compared
// with.
//  - Set REF: takes the tone playing now as the reference. Changes to a
//    yellow Cancel button while it listens to ~3 s of playing.
//  - Reference: the level every Auto Match aims for, in LUFS, "Not set"
//    until there is one. A readout, not a control: a loudness is something
//    you measure by ear on a tone you like, not a number you dial in.
//  - A | B: the two compare slots. Each holds a whole rig with its own
//    trim, so two matched rigs flip at equal level. During a staged switch
//    the heading names the rig loading. Select the other one to cancel.
// Buttons and a readout only, no knobs, so the panel is a menu to a screen
// reader and Tab walks REF, A, B. Same chrome and height as the gate and
// pitch decks so the three read as one family.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <optional>

#include "services/Services.h"
#include "widgets/ChromeTextButton.h"
#include "widgets/Popover.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

class MatchDeckPanel : public Popover, private ChainStore::Listener, private AutoMeasure::Listener {
public:
  static constexpr int kHeight = 85;
  // Gap between the panel's bottom edge and its anchor's top.
  static constexpr int kGap = 6;

  explicit MatchDeckPanel(Services& services);
  ~MatchDeckPanel() override;

  // "-18.4 LUFS", or "Not set" while there is no reference.
  static juce::String referenceText(const std::optional<double>& lufs);

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class Readout;
  struct ReferenceButton : ChromeTextButton {
    ReferenceButton() : ChromeTextButton("Set REF", help::Key::matchReference) {}
    void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
  };
  void chainChanged(const ChainState& chain) override;
  void autoMeasureChanged() override;

  Services& services_;
  ReferenceButton reference_;
  std::unique_ptr<Readout> readout_;
  SegmentedText compare_;
  bool pending_ = false;
};

}  // namespace t3k::ui
