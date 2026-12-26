#include "MatchGroup.h"

#include "core/Theme.h"

namespace t3k::ui {

namespace {

// The plate's knob-to-companion gap (Faceplate's kGroupGap).
constexpr int kGap = 10;
// Chrome boxes in a bottom-aligned row sit on the secondary-knob centreline.
constexpr int kChromeLift = theme::faceplateChromeLift(theme::kKnobSizeSecondary);
// "Match" runs a couple of px wider than the 36px face. The knob's slot
// takes this much of each gap so the dimmed wrapper does not clip the label.
constexpr int kLabelBleed = 4;

Knob::Options trimKnob() {
  Knob::Options o;
  o.label = "Match";
  o.size = theme::kKnobSizeSecondary;
  o.thumb = Knob::Thumb::secondary;
  o.variant = Knob::Variant::bipolar;  // noon = 0 dB
  // The parameter is ±24 dB around its centre, the main gains' scale.
  o.scale = &scales::gainDb();
  o.defaultValue = 0.5f;
  o.help = help::Key::matchTrim;
  return o;
}

}  // namespace

MatchGroup::MatchGroup(Services& services)
    : services_(services),
      auto_(Icon::Equal, ChromeIconButton::Tone::armed, help::Key::matchAuto),
      trim_(services.backend, "matchTrim", trimKnob()),
      power_(services.backend, "matchEnabled", help::Key::matchPower),
      deck_(services) {
  a11y::makeGroup(*this, "Loudness match");
  auto_.onClick = [this] { toggleMeasure(); };
  deck_.onDismiss = [this] { auto_.setOpen(false); };
  addAndMakeVisible(auto_);

  dim_.addAndMakeVisible(trim_);
  setPowered(power_.value(), false);
  power_.onValueChange = [this](bool on) { setPowered(on, true); };
  // Powered off, the wrapper's shield takes the pointer in the knob's place:
  // the knob's hint still resolves (to the wrapper's copy of it), and its
  // right-click or hold still reaches the deck. The deck holds REF
  // and A | B, which matter most before the first match switches the stage
  // on, so it must not hide behind a dimmed knob.
  dim_.setHelpText(help::text(help::Key::matchTrim));
  dim_.addMouseListener(&offPress_, true);
  addAndMakeVisible(dim_);
  addAndMakeVisible(power_);

  // Touch-and-hold on the knob is the right-click of the platform.
  trim_.onLongPress = [this] {
    if (isShowing() && trim_.isEnabled()) toggleDeck();
  };

  // Left to right as the group reads.
  auto_.setExplicitFocusOrder(1);
  dim_.setExplicitFocusOrder(2);
  power_.setExplicitFocusOrder(3);

  services_.matchReference.addListener(this);
  services_.matchLevel.addListener(this);
  autoMeasureChanged();

  setSize(kWidth, height());
}

MatchGroup::~MatchGroup() {
  dim_.removeMouseListener(&offPress_);
  services_.matchLevel.removeListener(this);
  services_.matchReference.removeListener(this);
  deck_.close();
}

void MatchGroup::autoMeasureChanged() {
  const bool listening = services_.matchReference.listening() || services_.matchLevel.listening();
  auto_.setOn(listening);
  // Keep the yellow listening cue visible even while the deck is open.
  auto_.setOpen(deck_.isOpen() && !listening);
}

void MatchGroup::toggleMeasure() {
  for (auto* measure : {&services_.matchReference, &services_.matchLevel}) {
    if (measure->listening()) {
      measure->toggle();
      return;
    }
  }
  // Nothing to aim for yet: this take is the reference.
  if (services_.chain.state().matchReference.has_value())
    services_.matchLevel.toggle();
  else
    services_.matchReference.toggle();
}

void MatchGroup::visibilityChanged() {
  if (!isVisible()) {
    offPress_.hold.cancel();
    deck_.dismiss();
  }
}

void MatchGroup::setPowered(bool on, bool animate) {
  // The shield only gates the pointer. Tab should skip a bypassed trim,
  // and a host bypass while adjusting it should leave a usable focus.
  if (!on && trim_.hasKeyboardFocus(true) && power_.isShowing()) power_.grabKeyboardFocus();
  if (on) offPress_.hold.cancel();
  trim_.setEnabled(on);
  dim_.setOff(!on, animate);
}

void MatchGroup::mouseDown(const juce::MouseEvent& e) {
  if (isSecondaryPress(e)) toggleDeck();
}

// A live knob forwards its own right-click through secondaryPress. Only
// while the wrapper is off, and its shield is what the pointer lands on, is
// the press this listener's to answer.
void MatchGroup::OffPress::mouseDown(const juce::MouseEvent& e) {
  hold.cancel();
  if (!group.dim_.isOff()) return;
  if (isSecondaryPress(e)) {
    group.toggleDeck();
  } else if (e.source.isTouch() &&
             group.trim_.faceBounds().contains(e.getEventRelativeTo(&group.trim_).getPosition())) {
    hold.start(Knob::kHoldMs, [this] {
      if (group.isShowing() && group.dim_.isOff()) group.toggleDeck();
    });
  }
}

void MatchGroup::OffPress::mouseDrag(const juce::MouseEvent& e) {
  if (e.position.getDistanceFrom(e.getMouseDownPosition().toFloat()) > Knob::kHoldSlop) hold.cancel();
}

void MatchGroup::toggleDeck() {
  if (deck_.isOpen()) {
    deck_.dismiss();
    return;
  }
  // Open toward the centre of the plate, clear of the taller tone knobs.
  // The Match group sits near the right edge when both effects are shown.
  const int gap = MatchDeckPanel::kGap + theme::kKnobSizePrimary - theme::kKnobSizeSecondary;
  deck_.open(*this, Popover::Align::right, gap, 0, Popover::Placement::above);
  autoMeasureChanged();
}

void MatchGroup::resized() {
  const int baseline = getHeight() - Knob::kEditorOverflow;  // the label slot's bottom edge
  const int chromeY = baseline - theme::kIconBoxSize + kChromeLift;
  const int knobX = theme::kIconBoxSize + kGap;
  auto_.setTopLeftPosition(0, chromeY);
  dim_.setBounds(knobX - kLabelBleed, 0, theme::kKnobSizeSecondary + 2 * kLabelBleed, getHeight());
  // The knob takes its slot's full width; the face stays centred in it.
  trim_.setBounds(0, 0, dim_.getWidth(), getHeight());
  power_.setTopLeftPosition(knobX + theme::kKnobSizeSecondary + kGap, chromeY);
}

}  // namespace t3k::ui
