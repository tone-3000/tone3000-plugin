#include "SplitPanel.h"

#include <cmath>

#include "core/Icons.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/KnobScale.h"
#include "core/Paint.h"
#include "widgets/Accessible.h"

namespace t3k::ui {

namespace split {

int slopeIndex(float normalised) {
  return juce::jlimit(0, kNumSlopes - 1, juce::roundToInt(normalised * static_cast<float>(kNumSlopes - 1)));
}

double bandGain(double hz, double crossoverHz, int slope, bool high) {
  static constexpr int kOrder[] = {1, 2, 4};  // the Butterworth order each band squares
  const int order = kOrder[juce::jlimit(0, kNumSlopes - 1, slope)];
  const double w = std::max(hz, 0.0) / std::max(crossoverHz, 1.0e-9);
  const double r = std::pow(w, 2 * order);
  return high ? r / (1.0 + r) : 1.0 / (1.0 + r);
}

juce::String describe(bool crossover, double crossoverHz, int slope) {
  const auto rate = juce::String(kSlopeDb[juce::jlimit(0, kNumSlopes - 1, slope)]) + " decibels per octave";
  const auto frequency = labels::toFixed(crossoverHz, 0) + " hertz";
  if (!crossover)
    return "Off: both chains get the whole signal. Set to split at " + frequency + ", " + rate + ".";
  return "Lows below " + frequency + " to the Left chain, highs above to the Right chain, " + rate + ".";
}

}  // namespace split

namespace {

constexpr int kSlopeCellWidth = theme::kIconBoxSize + 4;
// The response plot: a log axis over the audible band, magnitude from 0 dB
// (top) down to the floor.
constexpr double kPlotLowHz = 20.0, kPlotHighHz = 20000.0;
constexpr float kFloorDb = -30.0f;
constexpr int kLabelRow = 16;  // the band captions above the plot
constexpr float kCurveWidth = 1.5f;

Knob::Options frequencyKnob() {
  Knob::Options o;
  o.label = "Frequency";
  o.size = theme::kKnobSizeSecondary;
  o.thumb = Knob::Thumb::secondary;
  o.scale = &scales::splitHz();
  o.defaultValue = static_cast<float>(scales::splitHz().fromDisplay(split::kDefaultHz));
  o.help = help::Key::splitFrequency;
  return o;
}

}  // namespace

// Button
BranchButton::BranchButton(Services& services)
    : frequency_(services.backend, "splitFrequency"),
      slope_(services.backend, "splitSlope") {
  setTitle("Branch tools");
  setHelpText(help::text(help::Key::branchTools));
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  setSize(40, 40);
  frequency_.onChange = [this] { describeState(); };
  slope_.onChange = [this] { describeState(); };
  describeState();
}

void BranchButton::paintButton(juce::Graphics& g, bool hover, bool down) {
  const auto ring = getLocalBounds().toFloat().reduced(7.0f);
  const auto ink = crossover_ ? theme::kBrandYellow : theme::kWhite;
  const bool filled = hover || down || open_;
  g.setColour(filled ? ink : theme::kBlack);
  g.fillEllipse(ring);
  g.setColour(ink);
  g.drawEllipse(ring, 1.5f);
  Icons::draw(g, Icon::Plus, ring.reduced(5.0f), filled ? theme::kBlack : ink);
}

void BranchButton::setOpen(bool open) {
  if (open_ == open) return;
  open_ = open;
  repaint();
}

void BranchButton::setCrossover(bool crossover) {
  if (crossover_ == crossover) return;
  crossover_ = crossover;
  repaint();
  describeState();
}

void BranchButton::describeState() {
  setDescription(split::describe(crossover_, scales::splitHz().toDisplay(frequency_.normalised()),
                                 split::slopeIndex(slope_.normalised())));
}

// Response
// Both bands' magnitude on a log frequency axis, with the crossover
// frequency marked and the bands' flat sum as a hairline at 0 dB. The
// curves follow the parameters live (their own bindings), so a knob drag,
// automation or a preset redraws them.
class SplitPanel::Response : public juce::Component {
public:
  explicit Response(Backend& backend) : frequency_(backend, "splitFrequency"), slope_(backend, "splitSlope") {
    frequency_.onChange = [this] { changed(); };
    slope_.onChange = [this] { changed(); };
    setTitle("Crossover response");
    setHelpText(help::text(help::Key::splitResponse));
  }

  void setCrossover(bool crossover) {
    if (crossover_ == crossover) return;
    crossover_ = crossover;
    changed();
  }

  double crossoverHz() const { return scales::splitHz().toDisplay(frequency_.normalised()); }
  int slopeIndex() const { return split::slopeIndex(slope_.normalised()); }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, 8.0f, theme::kBlack);
    paint::border(g, box, 8.0f, theme::kBorder);

    auto inner = getLocalBounds().reduced(8, 4);
    const auto captions = inner.removeFromTop(kLabelRow);
    // Keep the cutoff visible even when the knob goes back to its label.
    const auto font = Fonts::mono(11);
    const auto cutoff = frequency_.normalised();
    paint::text(g, "LO", captions, font, theme::kWhite,
                juce::Justification::centredLeft);
    paint::text(g, scales::splitHz().format(cutoff), captions, font, theme::kBrandYellow,
                juce::Justification::centred);
    paint::text(g, "HI", captions, font, theme::kMuted,
                juce::Justification::centredRight);

    const auto plot = inner.reduced(0, 2).toFloat();
    const double fc = scales::splitHz().toDisplay(cutoff);
    const int slope = slopeIndex();
    const auto xFor = [&](double hz) {
      return plot.getX() +
             plot.getWidth() * static_cast<float>(std::log(hz / kPlotLowHz) / std::log(kPlotHighHz / kPlotLowHz));
    };
    const auto yFor = [&](double gain) {
      const float dB = juce::jlimit(kFloorDb, 0.0f, static_cast<float>(20.0 * std::log10(std::max(gain, 1.0e-6))));
      return plot.getY() + plot.getHeight() * (dB / kFloorDb);
    };

    // The flat sum (0 dB) and the crossover frequency.
    g.setColour(theme::kBorder);
    g.fillRect(juce::Rectangle<float>(plot.getX(), plot.getY(), plot.getWidth(), 1.0f));
    const float marker = xFor(fc);
    g.fillRect(juce::Rectangle<float>(marker - 0.5f, plot.getY(), 1.0f, plot.getHeight()));

    juce::Graphics::ScopedSaveState clip(g);
    g.reduceClipRegion(plot.expanded(0.0f, kCurveWidth).toNearestInt());
    const int steps = juce::jmax(2, juce::roundToInt(plot.getWidth()));
    for (const bool high : {true, false}) {  // the low band last, on top
      juce::Path path;
      for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        const double hz = kPlotLowHz * std::pow(kPlotHighHz / kPlotLowHz, t);
        const auto point = juce::Point<float>(plot.getX() + plot.getWidth() * static_cast<float>(t),
                                              yFor(split::bandGain(hz, fc, slope, high)));
        if (i == 0) path.startNewSubPath(point);
        else path.lineTo(point);
      }
      // Use the same light area fill as the block EQ response.
      const auto colour = high ? theme::kMuted : theme::kWhite;
      auto area = path;
      area.lineTo(plot.getBottomRight());
      area.lineTo(plot.getBottomLeft());
      area.closeSubPath();
      g.setColour(colour.withMultipliedAlpha(0.1f));
      g.fillPath(area);
      g.setColour(colour);
      g.strokePath(path, juce::PathStrokeType(kCurveWidth, juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
    }
    // Both Linkwitz-Riley bands meet at half amplitude.
    g.setColour(theme::kBrandYellow);
    g.fillEllipse(marker - 2.0f, yFor(0.5) - 2.0f, 4.0f, 4.0f);
  }

  // Read-only text for screen readers: what the split does with these
  // settings.
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    a11y::Spec spec;
    spec.role = juce::AccessibilityRole::staticText;
    spec.value = [this] { return split::describe(crossover_, crossoverHz(), slopeIndex()); };
    return a11y::handler(*this, std::move(spec));
  }

private:
  void changed() {
    repaint();
    a11y::valueChanged(*this);
  }

  ParamBinding frequency_, slope_;
  bool crossover_ = false;
};

// Panel
SplitPanel::SplitPanel(Services& services)
    : services_(services),
      power_(Icon::Power, ChromeIconButton::Tone::power, help::Key::splitPower),
      response_(std::make_unique<Response>(services.backend)),
      frequency_(services.backend, "splitFrequency", frequencyKnob()),
      slope_({{"12", help::Key::splitSlope12}, {"24", help::Key::splitSlope24}, {"48", help::Key::splitSlope48}},
             [] {
               auto style = SegmentedText::selection();
               style.onBg = theme::kHighlight;
               style.minCellWidth = kSlopeCellWidth;
               return style;
             }()),
      slopeBinding_(services.backend, "splitSlope") {
  // The section group spans the panel (its children keep panel
  // coordinates), so the power goes in after it: in front, where neither
  // the group nor its shield (up while the split is off) can take its
  // clicks.
  addAndMakeVisible(sections_);
  // The full-height group starts above the power in JUCE's default order.
  power_.setExplicitFocusOrder(1);
  power_.setTitle("Frequency split");
  power_.onClick = [this] { services_.chain.setSplit(!power_.isOn()); };
  addAndMakeVisible(power_);

  sections_.addAndMakeVisible(*response_);
  sections_.addAndMakeVisible(frequency_);
  sections_.addAndMakeVisible(slope_);
  for (int i = 0; i < split::kNumSlopes; ++i)
    if (auto* cell = slope_.getChildComponent(i))
      cell->setTitle(juce::String(split::kSlopeDb[i]) + " dB per octave");
  slope_.onCellClick = [this](int i) {
    slopeBinding_.set(static_cast<float>(i) / static_cast<float>(split::kNumSlopes - 1));
    slope_.select(i);
  };
  slopeBinding_.onChange = [this] { slope_.select(split::slopeIndex(slopeBinding_.normalised())); };
  slope_.select(split::slopeIndex(slopeBinding_.normalised()));

  services_.chain.addListener(this);
  sync();
  setTitle("Frequency split");
  setSize(kWidth, kHeight);
}

SplitPanel::~SplitPanel() { services_.chain.removeListener(this); }

void SplitPanel::chainChanged(const ChainState&) { sync(); }

void SplitPanel::sync() {
  const auto& state = services_.chain.state();
  const bool crossover = state.branch.has_value() && state.branch->crossover;
  power_.setOn(crossover);
  // The shield only blocks the pointer. A routing change can also arrive
  // via undo while keyboard focus is inside the section.
  const bool returnFocus = !crossover && sections_.hasKeyboardFocus(true);
  sections_.setEnabled(crossover);
  if (returnFocus && power_.isShowing()) power_.grabKeyboardFocus();
  sections_.setOff(!crossover);
  response_->setCrossover(crossover);
  repaint();  // the Slope label dims with its selector
}

void SplitPanel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);

  // The slope selector's label, on the knob labels' line (as the image
  // deck labels Diffuse).
  auto content = contentBounds();
  content.removeFromTop(kPadTop);
  content.reduce(kPadSide, 0);
  const int labelTop = content.getY() + theme::kKnobSizeSecondary + theme::kKnobLabelGap;
  const int slopeColumn = getWidth() - kBorder - kPadSide - kSectionWidth;
  // The label dims with the selector it names.
  const auto colour = sections_.isOff() ? theme::kGray.withMultipliedAlpha(theme::kDisabledOpacity) : theme::kGray;
  const juce::Rectangle<int> label{slopeColumn, labelTop, kSectionWidth, Knob::kLabelSlot};
  paint::text(g, "Slope (dB/oct)", label.expanded(kSectionGap / 2, 0), Fonts::sans(14), colour,
              juce::Justification::centred);
}

void SplitPanel::resized() {
  sections_.setBounds(getLocalBounds());
  auto content = contentBounds();
  content.removeFromTop(kPadTop);
  content.removeFromBottom(kPadBottom);
  content.reduce(kPadSide, 0);
  const int faceCentreY = content.getY() + theme::kKnobSizeSecondary / 2;

  // Power: the lead, on the knob face's centre line.
  power_.setTopLeftPosition(content.getX(), faceCentreY - theme::kIconBoxSize / 2);
  int x = content.getX() + theme::kIconBoxSize + kLeadGap;

  // Response: as tall as a knob with its label, so it lines up with both.
  const int responseHeight = theme::kKnobSizeSecondary + theme::kKnobLabelGap + Knob::kLabelSlot;
  response_->setBounds(x, content.getY(), kResponseWidth, responseHeight);
  x += kResponseWidth + kSectionGap;

  // Frequency knob, centred in its column (its nowrap label can overflow
  // the face symmetrically).
  const int knobHeight = Knob::heightFor(theme::kKnobSizeSecondary);
  frequency_.setBounds(x, content.getY(), kSectionWidth, knobHeight);
  x += kSectionWidth + kSectionGap;

  // Slope: the selector centred on the knob face's centre line.
  slope_.setTopLeftPosition(x + (kSectionWidth - slope_.getWidth()) / 2, faceCentreY - slope_.getHeight() / 2);
}

}  // namespace t3k::ui
