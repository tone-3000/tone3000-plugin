// The faceplate's loudness match group: [=] [Match] [power], plus the
// advanced deck (MatchDeckPanel). Native: LoudnessMatch.h and
// plugin/docs/loudness-match.md.
//  - Match: the output trim that levels this tone to the reference, ±24 dB
//    around noon. Auto Match sets it; it stays an ordinary knob to nudge by
//    ear, and Alt/Option-click puts it back to 0 dB.
//  - (=): Auto Match, the house glyph for "listen and level" (Auto Balance,
//    Auto Align). Armed (yellow) while it listens to ~3 s of playing; a
//    second click cancels. With no reference yet, the take sets the
//    reference instead, so the first press on a tone you like and the next
//    press on any other tone is the whole workflow.
//  - Power: the trim on/off. Off, the knob dims and goes inert and the tone
//    plays at its own level; the auto button stays live, since a match
//    switches the stage on.
// Same shape and gestures as the gate and pitch groups: right-click anywhere
// on the group (Ctrl-click on macOS, touch-and-hold on the knob, Shift+F10
// from the keyboard) opens the deck above the plate. Hidden until Plugin
// Settings > Show Loudness Match asks for it; a powered match always shows,
// so a preset's level is never set from a hidden knob.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "MatchDeckPanel.h"
#include "core/DelayedCall.h"
#include "services/AutoMeasure.h"
#include "services/Services.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/ChromeIconButton.h"
#include "widgets/DimGroup.h"
#include "widgets/ParamControls.h"
#include "widgets/SecondaryPress.h"

namespace t3k::ui {

class MatchGroup : public juce::Component, public SecondaryPressTarget, private AutoMeasure::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::groupHandler(*this); }
  // The auto box, the knob and the power box, with the plate's
  // knob-to-companion gap between them.
  static constexpr int kWidth = theme::kIconBoxSize + 10 + theme::kKnobSizeSecondary + 10 + theme::kIconBoxSize;
  // As tall as a secondary knob column (the plate bottom-aligns it).
  static int height() { return Knob::heightFor(theme::kKnobSizeSecondary); }

  explicit MatchGroup(Services& services);
  ~MatchGroup() override;

  void resized() override;
  // The plate hides the group (Show Loudness Match view setting): its deck
  // goes too.
  void visibilityChanged() override;
  // Right-click on the group's own space toggles the deck; the knob and the
  // buttons forward theirs here.
  void mouseDown(const juce::MouseEvent& e) override;
  void secondaryPress(const juce::MouseEvent&) override { toggleDeck(); }
  void keyboardContextMenu() override { toggleDeck(); }

private:
  // The knob's right-click or touch hold while dimmed. Powered off, the wrapper's
  // shield takes the pointer in the knob's place and forwards nothing, and
  // the deck (REF, A | B) is what a player needs before the first match has
  // switched the stage on. A listener of its own, not the group: a
  // component listening to its children would also relay their wheel turns
  // to its parent.
  struct OffPress : juce::MouseListener {
    explicit OffPress(MatchGroup& g) : group(g) {}
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent&) override { hold.cancel(); }
    MatchGroup& group;
    DelayedCall hold;
  };

  void setPowered(bool on, bool animate);
  void autoMeasureChanged() override;
  // The (=) press: cancel whichever measurement is listening, else start
  // the one the state calls for.
  void toggleMeasure();
  void toggleDeck();

  Services& services_;
  ChromeIconButton auto_;
  DimGroup dim_;
  ParamKnob trim_;
  ParamPowerButton power_;
  MatchDeckPanel deck_;
  OffPress offPress_{*this};
};

}  // namespace t3k::ui
