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

// The deck's 36px control row holds the readout, Set REF and the rig
// switch. Its inset highlight follows the header's Mono/Stereo switch.
constexpr int kPadX = 16, kPadY = 12;
constexpr int kRow = theme::kKnobSizeSecondary;
constexpr int kReadingWidth = 100;  // "-70.0 LUFS", 17px bold
constexpr int kButtonWidth = 88;
constexpr int kGapX = 10;
constexpr int kInset = 4;
constexpr int kHeadingHeight = 17;

SegmentedText::Style compareStyle() {
  auto style = SegmentedText::selection();
  style.minCellWidth = 44;
  style.fontPx = 14;
  // The deck paints the pill behind the two full-height hit targets.
  style.track = juce::Colours::transparentBlack;
  return style;
}

}  // namespace

// Readout
// The stored value remains intact during a new take, including on cancel.
class MatchDeckPanel::Readout : public juce::Component {
public:
  Readout() {
    setTitle("Reference");
    setHelpText(help::text(help::Key::matchReferenceLevel));
  }

  void update(const std::optional<double>& lufs, bool listening) {
    if (level_ == lufs && listening_ == listening) return;
    level_ = lufs;
    listening_ = listening;
    repaint();
    a11y::valueChanged(*this);
  }

  juce::String text() const { return listening_ ? juce::String("Listening") : referenceText(level_); }

  void paint(juce::Graphics& g) override {
    paint::text(g, text(), getLocalBounds(), Fonts::sans(17, true),
                listening_ ? theme::kBrandYellow : theme::kWhite);
  }

  // "Reference, -18.4 LUFS".
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    a11y::Spec spec;
    spec.role = juce::AccessibilityRole::staticText;
    spec.value = [this] { return text(); };
    spec.help = a11y::fixed("The loudness Auto Match levels a tone to.");
    return a11y::handler(*this, std::move(spec));
  }

private:
  std::optional<double> level_;
  bool listening_ = false;
};

void MatchDeckPanel::ReferenceButton::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto box = getLocalBounds().toFloat();
  const float radius = box.getHeight() / 2;
  if (isArmed()) {
    paint::fill(g, box, radius, theme::kBrandYellow);
  } else {
    if (highlighted || down) paint::fill(g, box, radius, theme::kHighlight);
    paint::border(g, box, radius, theme::kWhite);
  }
  paint::text(g, getButtonText(), getLocalBounds(), Fonts::sans(14), isArmed() ? theme::kBlack : theme::kWhite,
              juce::Justification::centred);
}

// Panel
MatchDeckPanel::MatchDeckPanel(Services& services)
    : services_(services),
      readout_(std::make_unique<Readout>()),
      compare_(std::vector<SegmentedText::Cell>{{"A", help::Key::compareA}, {"B", help::Key::compareB}},
               compareStyle()) {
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
  };
  addAndMakeVisible(compare_);

  // Tab and the arrows walk the panel as it reads: Set REF, A, B.
  reference_.setExplicitFocusOrder(1);
  compare_.setExplicitFocusOrder(2);

  services_.chain.addListener(this);
  services_.matchReference.addListener(this);
  chainChanged(services_.chain.state());
  autoMeasureChanged();

  primaryOnly = true;          // right-click toggles the panel; don't dismiss on it
  dismissOnAnchorPress = true;
  setSize(2 * kBorder + 4 * kPadX + kReadingWidth + kGapX + kButtonWidth + compare_.getWidth() + 2 * kInset,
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
  readout_->update(chain.matchReference, reference_.isArmed());
  if (compare_.isOn(chain.compareSlot) && pending_ == chain.comparePending) return;
  pending_ = chain.comparePending;
  compare_.select(chain.compareSlot);
  const bool a = chain.compareSlot == 0;
  compare_.getChildComponent(0)->setHelpText(pending_ && !a ? "A: cancel the switch and keep rig A."
                                                           : help::text(help::Key::compareA));
  compare_.getChildComponent(1)->setHelpText(pending_ && a ? "B: cancel the switch and keep rig B."
                                                          : help::text(help::Key::compareB));
  repaint();
  if (isOpen()) {
    if (pending_)
      help::announce(a ? "Loading rig A. Select B to cancel." : "Loading rig B. Select A to cancel.");
    else
      help::announce(a ? "Rig A selected" : "Rig B selected");
  }
}

void MatchDeckPanel::autoMeasureChanged() {
  const bool listening = services_.matchReference.listening();
  reference_.setArmed(listening);
  reference_.setTitle(listening ? "Cancel reference measurement" : "Set reference");
  reference_.setButtonText(listening ? "Cancel" : "Set REF");
  reference_.setHelpText(listening ? "REF: stop measuring and keep the previous reference."
                                   : help::text(help::Key::matchReference));
  readout_->update(services_.chain.state().matchReference, listening);
}

void MatchDeckPanel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);

  const auto content = contentBounds().reduced(kPadX, kPadY);
  const auto heading = content.withHeight(kHeadingHeight);
  const auto track = compare_.getBounds().expanded(kInset, 0);
  const auto label = pending_ ? (compare_.isOn(0) ? "Loading A" : "Loading B") : "Compare";
  paint::text(g, "Reference", heading, Fonts::sans(14), theme::kMuted);
  paint::text(g, label, heading.withLeft(track.getX()), Fonts::sans(14),
              pending_ ? theme::kBrandYellow : theme::kMuted, juce::Justification::centred);
  g.setColour(theme::kBorder);
  g.fillRect(track.getX() - kPadX, content.getY(), 1, content.getHeight());

  paint::fill(g, track.toFloat(), kRow / 2.0f, theme::kSurfaceRaised);
  const auto selected = compare_.getChildComponent(compare_.isOn(0) ? 0 : 1);
  const auto highlight = selected->getBounds().translated(compare_.getX(), compare_.getY()).reduced(0, kInset);
  paint::fill(g, highlight.toFloat(), highlight.getHeight() / 2.0f, theme::kHighlight);
}

void MatchDeckPanel::resized() {
  auto row = contentBounds().reduced(kPadX, kPadY).removeFromBottom(kRow);
  readout_->setBounds(row.removeFromLeft(kReadingWidth));
  row.removeFromLeft(kGapX);
  reference_.setBounds(row.removeFromLeft(kButtonWidth));
  compare_.setBounds(row.removeFromRight(compare_.getWidth() + kInset).withTrimmedRight(kInset));
}

}  // namespace t3k::ui
