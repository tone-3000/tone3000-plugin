// The match group's advanced panel (right-click the group; touch-and-hold
// the knob): what the trim is measured against, and the rig it is compared
// with.
//  - REF: takes the tone playing now as the reference. Armed (yellow) while
//    it listens to ~3 s of playing; a second click cancels. The text is its
//    own label, like the pitch deck's STEP.
//  - Reference: the level every Auto Match aims for, in LUFS, "Not set"
//    until there is one. A readout, not a control: a loudness is something
//    you measure by ear on a tone you like, not a number you dial in.
//  - A | B: the two compare slots. Each holds a whole rig with its own
//    trim, so two matched rigs flip at equal level. The cell showing is the
//    rig playing; clicking the other flips.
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
  void chainChanged(const ChainState& chain) override;
  void autoMeasureChanged() override;
  // The columns after REF: the readout's and the compare cells'.
  juce::Rectangle<int> referenceColumn() const;
  juce::Rectangle<int> compareColumn() const;

  Services& services_;
  ChromeTextButton reference_;
  std::unique_ptr<Readout> readout_;
  SegmentedText compare_;
};

}  // namespace t3k::ui
