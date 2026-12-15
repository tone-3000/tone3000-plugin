#include "MatchDeckPanel.h"

#include <vector>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Labels.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Accessible.h"

namespace t3k::ui {

namespace {

// The gate deck's padding and column gap (see GateDeckPanel.cpp).
constexpr int kPadTop = 14, kPadSide = 16, kPadBottom = 8;
constexpr int kColumnGap = 18;
// REF leads the panel the way PRE leads the Spread panel: its own margin,
// centred in the panel's height.
constexpr int kRefMargin = 12;
// Sized for the widest reading ("-70.0 LUFS" at 14px) and for "Compare".
constexpr int kReferenceWidth = 84;
constexpr int kCompareWidth = 64;
// A knob's label slot, so the two captions sit on the decks' label line.
constexpr int kLabelHeight = 17;
constexpr float kTextPx = 14;

juce::Rectangle<int> padded(juce::Rectangle<int> content) {
  content.removeFromTop(kPadTop);
  content.removeFromBottom(kPadBottom);
  content.reduce(kPadSide, 0);
  return content;
}

// White for the rig showing, muted for the other, on the shared track; the
// cells square up to the chrome box like the pan rail's.
SegmentedText::Style compareStyle() {
  auto style = SegmentedText::selection();
  style.minCellWidth = theme::kIconBoxSize;
  return style;
}

}  // namespace

// Readout
// The reference level as read-only text, where a deck knob's face would be.
class MatchDeckPanel::Readout : public juce::Component {
public:
  Readout() {
    setTitle("Reference");
    setHelpText(help::text(help::Key::matchReferenceLevel));
  }

  void setLevel(const std::optional<double>& lufs) {
    if (level_ == lufs) return;
    level_ = lufs;
    repaint();
    a11y::valueChanged(*this);
  }

  void paint(juce::Graphics& g) override {
    paint::text(g, referenceText(level_), getLocalBounds(), Fonts::sans(kTextPx),
                level_.has_value() ? theme::kWhite : theme::kSubtle, juce::Justification::centred);
  }

  // "Reference, -18.4 LUFS".
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    a11y::Spec spec;
    spec.role = juce::AccessibilityRole::staticText;
    spec.value = [this] { return referenceText(level_); };
    spec.help = a11y::fixed("The loudness Auto Match levels a tone to.");
    return a11y::handler(*this, std::move(spec));
  }

private:
  std::optional<double> level_;
};

// Panel
MatchDeckPanel::MatchDeckPanel(Services& services)
    : services_(services),
      reference_("REF", help::Key::matchReference),
      readout_(std::make_unique<Readout>()),
      compare_(std::vector<SegmentedText::Cell>{{"A", help::Key::compareA}, {"B", help::Key::compareB}},
               compareStyle()) {
  // "REF" is the label on screen; a screen reader gets the action.
  reference_.setTitle("Set reference");
  reference_.setToggleable(true);
  reference_.onClick = [this] { services_.matchReference.toggle(); };
  addAndMakeVisible(reference_);
  addAndMakeVisible(*readout_);

  if (auto* a = compare_.getChildComponent(0)) a->setTitle("Rig A");
  if (auto* b = compare_.getChildComponent(1)) b->setTitle("Rig B");
  compare_.onCellClick = [this](int index) {
    // The cell showing is the rig playing (or on its way in): only the
    // other one flips.
    if (index == services_.chain.state().compareSlot) return;
    services_.chain.toggleCompare();
    help::announce(index == 0 ? "Rig A selected" : "Rig B selected");
  };
  addAndMakeVisible(compare_);

  // Tab and the arrows walk the panel as it reads: REF, A, B. (JUCE's own
  // order is top to bottom first, and the cells sit a few px above REF.)
  reference_.setExplicitFocusOrder(1);
  compare_.setExplicitFocusOrder(2);

  services_.chain.addListener(this);
  services_.matchReference.addListener(this);
  chainChanged(services_.chain.state());
  autoMeasureChanged();

  primaryOnly = true;          // right-click toggles the panel; don't dismiss on it
  dismissOnAnchorPress = true; // the anchor is the Match knob, a control
  setSize(2 * kBorder + 2 * kPadSide + kRefMargin + reference_.getWidth() + kColumnGap + kReferenceWidth +
              kColumnGap + kCompareWidth,
          kHeight);
}

MatchDeckPanel::~MatchDeckPanel() {
  services_.matchReference.removeListener(this);
  services_.chain.removeListener(this);
}

juce::String MatchDeckPanel::referenceText(const std::optional<double>& lufs) {
  return lufs.has_value() ? labels::toFixed(*lufs, 1) + " LUFS" : juce::String("Not set");
}

// A sync never rebuilds a control: the flip's own click may be on the stack
// (the store notifies inside the action).
void MatchDeckPanel::chainChanged(const ChainState& chain) {
  readout_->setLevel(chain.matchReference);
  compare_.select(chain.compareSlot);
}

void MatchDeckPanel::autoMeasureChanged() { reference_.setArmed(services_.matchReference.listening()); }

juce::Rectangle<int> MatchDeckPanel::referenceColumn() const {
  const auto content = padded(contentBounds());
  return content.withX(content.getX() + kRefMargin + reference_.getWidth() + kColumnGap).withWidth(kReferenceWidth);
}

juce::Rectangle<int> MatchDeckPanel::compareColumn() const {
  const auto reference = referenceColumn();
  return reference.withX(reference.getRight() + kColumnGap).withWidth(kCompareWidth);
}

void MatchDeckPanel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);

  // Captions on the knob decks' label line: neither control is a knob, so
  // the panel draws them (as the image deck does for Diffuse).
  const auto caption = [&](const char* text, juce::Rectangle<int> column) {
    paint::text(g, text,
                column.withY(column.getY() + theme::kKnobSizeSecondary + theme::kKnobLabelGap)
                    .withHeight(kLabelHeight),
                Fonts::sans(kTextPx), theme::kGray, juce::Justification::centred);
  };
  caption("Reference", referenceColumn());
  caption("Compare", compareColumn());
}

void MatchDeckPanel::resized() {
  const auto content = padded(contentBounds());
  // REF: first, centred in the panel's height (the text is its own label).
  reference_.setTopLeftPosition(content.getX() + kRefMargin,
                                getLocalBounds().getCentreY() - reference_.getHeight() / 2);

  // The reading and the cells take the row a deck knob's face would.
  const auto reference = referenceColumn();
  readout_->setBounds(reference.withHeight(theme::kKnobSizeSecondary));
  const auto compare = compareColumn();
  compare_.setTopLeftPosition(compare.getCentreX() - compare_.getWidth() / 2,
                              compare.getY() + (theme::kKnobSizeSecondary - compare_.getHeight()) / 2);
}

}  // namespace t3k::ui
