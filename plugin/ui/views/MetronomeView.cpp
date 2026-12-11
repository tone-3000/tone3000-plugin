#include "MetronomeView.h"

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "views/TunerView.h"

namespace t3k::ui {

namespace {

constexpr int kBars = 6, kBarW = 40, kBarGap = 10, kBarH = 320, kSideGap = 24;
constexpr int kBarsW = kBars * kBarW + (kBars - 1) * kBarGap;
constexpr int kCentreW = 316;
constexpr int kRowW = 2 * kBarsW + 2 * kSideGap + kCentreW;
constexpr float kBpmPx = 120, kCaptionPx = 20;
constexpr int kKnobSize = theme::kKnobSizePrimary, kKnobColumn = 80, kKnobSpread = 130, kRowGap = 8;
constexpr float kButtonScale = 2;  // the power button, drawn at the standard chrome size doubled
// Bar colours from the centre outward: blue, yellow, red, two bars each.
const juce::Colour kBarColours[kBars] = {theme::kBrandBlue, theme::kBrandBlue, theme::kBrandYellow,
                                         theme::kBrandYellow, theme::kBrandRed,  theme::kBrandRed};

// Defaults: 100 BPM, half volume (still clear over a distorted amp).
constexpr float kVolumeDefault = 0.5f;
const float kTempoDefault = static_cast<float>(scales::bpm().fromDisplay(100));

// Detented at one display unit (1 BPM, 1 %), so the arrows and the wheel
// step by one, as on any detented knob: the plain 1 % of range would be
// 3.8 BPM, and Shift has nothing finer to give.
Knob::Options dialKnob(const char* label, const KnobScale& scale, int units, float def, help::Key help) {
  Knob::Options o;
  o.label = label;
  o.size = kKnobSize;
  o.scale = &scale;
  o.defaultValue = def;
  o.steps = units + 1;
  o.help = help;
  return o;
}

}  // namespace

MetronomeView::MetronomeView(Services& services)
    : close_(Icon::X, TunerView::kCloseBox, TunerView::kCloseGlyph),
      power_(services.backend, "metronomeEnabled",
             services.chain.state().standalone ? help::Key::metronomeToggleStandalone : help::Key::metronomeToggle),
      tempo_(services.backend, "metronomeBpm",
             dialKnob("Tempo", scales::bpm(), 380, kTempoDefault, help::Key::metronomeTempo)),
      volume_(services.backend, "metronomeVolume",
              dialKnob("Volume", scales::percent(), 100, kVolumeDefault, help::Key::metronomeVolume)),
      backend_(services.backend),
      clock_(services.clock),
      standalone_(services.chain.state().standalone) {
  setOpaque(true);
  close_.setName("Close metronome");
  close_.onClick = [this] {
    if (onClose) onClose();
  };
  power_.onValueChange = [this](bool on) { setAnimating(on); };
  setAnimating(power_.value());
  // Readout: knob emits here (the binding is silent mid-drag), the rest below.
  tempo_.onValueChange = [this](float) { repaint(centre_); };
  const auto echoToKnob = tempo_.binding().onChange;
  tempo_.binding().onChange = [this, echoToKnob] {
    echoToKnob();
    repaint(centre_);
  };
  for (auto* child : std::initializer_list<juce::Component*>{&close_, &power_, &tempo_, &volume_})
    addAndMakeVisible(*child);
}

MetronomeView::~MetronomeView() { clock_.removeListener(this); }

// With nothing focused (PluginRoot's FocusPolicy), Up / Down step the tempo
// exactly as the focused tempo knob would: the one view-wide value key,
// since no control draws a focus ring and Tab is a screen-reader path
// (native-ui.md 5.8a). Space starts / stops the click in the standalone app
// only: in a DAW it is the host's. Every other key is the knobs' own or
// PluginRoot's (Escape closes the view as it does any screen).
bool MetronomeView::keyPressed(const juce::KeyPress& key) {
  using KP = juce::KeyPress;
  if (key.getModifiers().isCommandDown() || key.getModifiers().isAltDown() || key.getModifiers().isCtrlDown())
    return false;
  if (key.isKeyCode(KP::upKey) || key.isKeyCode(KP::downKey))
    return !hasKeyboardFocus(true) && tempo_.keyPressed(key);
  if (!standalone_ || key != KP::spaceKey) return false;
  power_.onClick();
  return true;
}

// Follows the audio's own beat position, so the bars peak with the click.
// Repaints only when the lit bars change.
void MetronomeView::tick() {
  pulse_.set(backend_.getMetronomeBeats());
  const int lit = static_cast<int>(std::ceil(pulse_.level() * kBars));
  if (lit == lit_ && pulse_.leftSide() == litLeft_) return;
  lit_ = lit;
  litLeft_ = pulse_.leftSide();
  repaint(leftRow_);
  repaint(rightRow_);
}

void MetronomeView::setAnimating(bool on) {
  clock_.removeListener(this);
  pulse_.reset();
  lit_ = 0;
  if (on) clock_.addListener(this);
  repaint(leftRow_);
  repaint(rightRow_);
}

void MetronomeView::placeScaled(juce::Component& button, int x, int y) {
  button.setTopLeftPosition(x, y);
  button.setTransform(juce::AffineTransform::scale(kButtonScale, kButtonScale, static_cast<float>(x), static_cast<float>(y)));
}

void MetronomeView::resized() {
  const auto area = getLocalBounds();
  close_.setBounds(area.getRight() - TunerView::kCloseRight - TunerView::kCloseBox,
                   area.getY() + TunerView::kCloseTop, TunerView::kCloseBox, TunerView::kCloseBox);

  const int x0 = area.getX() + (area.getWidth() - kRowW) / 2;
  const int y0 = area.getY() + (area.getHeight() - kBarH) / 2;
  leftRow_ = {x0, y0, kBarsW, kBarH};
  rightRow_ = {x0 + kRowW - kBarsW, y0, kBarsW, kBarH};
  centre_ = {x0 + kBarsW + kSideGap, y0, kCentreW, kBarH};

  // Top to bottom: the BPM, the two knobs, power.
  const int knobH = Knob::heightFor(kKnobSize);
  const int bpmH = static_cast<int>(kBpmPx + kCaptionPx);
  const int powerSize = static_cast<int>(power_.getWidth() * kButtonScale);
  const int knobsY = centre_.getY() + bpmH + kRowGap;
  tempo_.setBounds(centre_.getCentreX() - (kKnobSpread + kKnobColumn) / 2, knobsY, kKnobColumn, knobH);
  volume_.setBounds(centre_.getCentreX() + (kKnobSpread - kKnobColumn) / 2, knobsY, kKnobColumn, knobH);
  placeScaled(power_, centre_.getCentreX() - powerSize / 2, knobsY + knobH + 2 * kRowGap);
}

void MetronomeView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  const auto clip = g.getClipBounds();
  if (clip.intersects(leftRow_)) paintBars(g, true, leftRow_);
  if (clip.intersects(rightRow_)) paintBars(g, false, rightRow_);
  if (clip.intersects(centre_)) paintReadout(g);
}

void MetronomeView::paintBars(juce::Graphics& g, bool left, juce::Rectangle<int> row) const {
  const int lit = left == litLeft_ ? lit_ : 0;
  for (int slot = 0; slot < kBars; ++slot) {
    const int index = left ? kBars - 1 - slot : slot;  // 0 = innermost
    const auto b = juce::Rectangle<int>(row.getX() + slot * (kBarW + kBarGap), row.getY(), kBarW, kBarH).toFloat();
    // The short edge faces the centre so both sides recede toward the BPM.
    const float outerX = left ? b.getX() : b.getRight(), innerX = left ? b.getRight() : b.getX();
    juce::Path p;
    p.startNewSubPath(outerX, b.getY());
    p.lineTo(innerX, b.getY() + b.getHeight() * TunerView::kTaperTop);
    p.lineTo(innerX, b.getY() + b.getHeight() * TunerView::kTaperBottom);
    p.lineTo(outerX, b.getBottom());
    p.closeSubPath();
    g.setColour(index < lit ? kBarColours[index] : theme::kSurfaceRaised);
    g.fillPath(p);
  }
}

void MetronomeView::paintReadout(juce::Graphics& g) const {
  const double bpm = scales::bpm().toDisplay(tempo_.value());
  const auto number = juce::String(juce::roundToInt(bpm));
  const auto numberBox = centre_.withHeight(static_cast<int>(kBpmPx));
  const auto font = Fonts::sans(kBpmPx, true);
  g.setColour(theme::kWhite);
  juce::GlyphArrangement glyphs;
  glyphs.addLineOfText(font, number, numberBox.getCentreX() - Fonts::width(font, number) / 2,
                       numberBox.getY() + Fonts::cssBaseline(font, kBpmPx));
  glyphs.draw(g);
  paint::capText(g, "BPM", numberBox.withTop(numberBox.getBottom()).withHeight(static_cast<int>(kCaptionPx)).toFloat(),
                 Fonts::mono(kCaptionPx), kCaptionPx, theme::kGray, juce::Justification::centred);
}

}  // namespace t3k::ui
