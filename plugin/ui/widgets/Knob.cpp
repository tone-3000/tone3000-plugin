#include "Knob.h"
#include "widgets/Accessible.h"

#include <cmath>

#include "DragScroller.h"
#include "KnobFace.h"
#include "MidiExpressionPanel.h"
#include "Popover.h"
#include "SecondaryPress.h"
#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Wheel.h"

namespace t3k::ui {

// The value text, drawn in the overlay layer over the knob's label slot. A
// readout wider than the face ("-65 dB" under a 36px gate) has to spill
// past the column, but JUCE only redraws a component inside its own bounds
// and every parent clips to theirs, so painted from the knob it is cut at
// the column edge. Up in the overlay it has its own bounds and nothing
// above it.
class Knob::Readout : public juce::Component {
public:
  Readout() {
    setInterceptsMouseClicks(false, false);
    setAccessible(false);  // the knob's slider handler already reports the value
  }

  void setText(const juce::String& text) {
    if (text_ == text) return;
    text_ = text;
    repaint();
  }

  void paint(juce::Graphics& g) override {
    g.setFont(Fonts::sans(kLabelSize));
    g.setColour(theme::kWhite);
    g.drawText(text_, getLocalBounds(), juce::Justification::centred, false);
  }

private:
  juce::String text_;
};

namespace {

constexpr float kBaseSensitivity = 0.006f;  // value per design px
constexpr float kFineFactor = 8.0f;
// Label -> readout swap is debounced on press so a quick tap (half of a
// double-tap heading into the editor) never flashes the value; it also
// lingers after release instead of snapping back.
constexpr int kReadoutShowMs = 150;
constexpr int kReadoutHoldMs = 250;
// Touch double tap: the usual recogniser window, and a slop wide enough for
// two taps by the same finger without being a drag.
constexpr int kDoubleTapMs = 300;
constexpr float kDoubleTapSlop = 24.0f;
// Touch-and-hold: the system's own long-press delay; travel beyond the slop
// turns the hold into a drag.
constexpr int kHoldMs = 500;
constexpr float kHoldSlop = 8.0f;
// Bipolar centre detent window (coarse drag only).
constexpr float kDetent = 0.02f;
// Arrow key step (of the normalised range); Shift divides by kFineFactor.
constexpr float kKeyStep = 0.01f;
constexpr int kKeyReadoutMs = 600;

// Wheel. Sensitivity is per web px (core/Wheel.h), set so one notch
// (wheel::kNotchPixels, a Windows click) moves what one arrow key does
// (kKeyStep): ~1 % of the range, where the drag's 0.006 per px would jump
// far more.
constexpr double kWheelPixelsPerNotch = wheel::kNotchPixels;
constexpr float kWheelSensitivity = kKeyStep / static_cast<float>(wheel::kNotchPixels);
// A gap longer than this starts a new burst; matches DragScroller::kWheelBurstMs
// so one burst is one host gesture.
constexpr int kWheelBurstMs = 250;

const juce::Colour kEditorBorder = juce::Colour(235, 235, 245).withAlpha(0.3f);

// Indicator angle in degrees from noon (-135..135) for a variant.
float angleFor(Knob::Variant variant, float v) {
  switch (variant) {
    case Knob::Variant::panLeft: return juce::jlimit(0.0f, 0.5f, v) / 0.5f * 135.0f - 135.0f;
    case Knob::Variant::panRight: return (juce::jlimit(0.5f, 1.0f, v) - 0.5f) / 0.5f * 135.0f;
    case Knob::Variant::full:
    case Knob::Variant::bipolar: break;
  }
  return juce::jlimit(0.0f, 1.0f, v) * 270.0f - 135.0f;
}

// Every centred variant reads zero at noon; a plain knob at the start of travel.
float arcFromFor(Knob::Variant variant) { return variant == Knob::Variant::full ? -135.0f : 0.0f; }

}  // namespace

Knob::Knob(Options options) : options_(std::move(options)) {
  setSize(options_.size, heightFor(options_.size));
  // Labels wider than the knob ("Crossover" under a 36px knob) overflow the
  // column, as the web's `overflow: visible` slot did. That only reaches as
  // far as the parents let it; the readout, which changes while it shows,
  // floats in the overlay instead (see Readout).
  setPaintingIsUnclipped(true);
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  setViewportIgnoreDragFlag(true);  // a touch drag turns the knob, not the page
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(false);  // Tab reaches a knob; a click leaves the host's keys alone
  setTitle(options_.label);
  if (options_.help) setHelpText(help::text(*options_.help));
  live_ = emitted_ = value_ = juce::jlimit(options_.min, options_.max, options_.min);
}

Knob::~Knob() = default;

// The face is centred in whatever width the component was given; the label
// takes the full width, so a parent can widen a knob to let a long label
// overflow the face symmetrically (the web's nowrap label under a 60px knob).
juce::Rectangle<int> Knob::faceBounds() const {
  const int y = options_.labelOnTop ? kEditorOverflow + kLabelSlot + theme::kKnobLabelGap : 0;
  return {(getWidth() - options_.size) / 2, y, options_.size, options_.size};
}

juce::Rectangle<int> Knob::labelBounds() const {
  const int y = options_.labelOnTop ? kEditorOverflow : options_.size + theme::kKnobLabelGap;
  return {0, y, getWidth(), kLabelSlot};
}

void Knob::setValue(float normalised) {
  if (dragging_ || wheelActive_) return;  // the pointer owns the value mid-gesture
  const float v = juce::jlimit(options_.min, options_.max, normalised);
  live_ = emitted_ = v;
  if (juce::exactlyEqual(v, value_)) return;
  value_ = v;
  repaint();
  syncReadout();
  a11y::valueChanged(*this);
}

void Knob::emit(float v) {
  const bool changed = !juce::exactlyEqual(value_, v);
  emitted_ = v;
  value_ = v;
  repaint();
  syncReadout();
  if (changed)
    a11y::valueChanged(*this);
  if (onChange) onChange(v);
}

bool Knob::resetToDefault() {
  if (!options_.defaultValue) return false;
  const float fallback = *options_.defaultValue;
  live_ = fallback;
  emit(fallback);
  if (onReset) onReset();
  return true;
}

float Knob::snapToStep(float v) const {
  if (!options_.steps || *options_.steps < 2) return v;
  const float span = options_.max - options_.min;
  const float unit = span / static_cast<float>(*options_.steps - 1);
  return options_.min + std::round((v - options_.min) / unit) * unit;
}

void Knob::applyLive(float next, bool fine) {
  // Accumulate raw: the detents are applied to the emitted value only, so
  // drag progress keeps counting while the readout rests on centre (or a
  // step) and the knob glides out the far side of the window.
  const float raw = juce::jlimit(options_.min, options_.max, next);
  live_ = raw;
  const float v = effectiveValue(raw, fine);
  if (juce::exactlyEqual(v, emitted_)) return;
  emit(v);
}

// The value applyLive would emit for `raw`: clamped, with the bipolar centre
// detent and the detents applied. Pure, so the wheel can ask "would this
// change anything?" before opening a gesture.
float Knob::effectiveValue(float raw, bool fine) const {
  const float c = juce::jlimit(options_.min, options_.max, raw);
  const bool snap = options_.variant == Variant::bipolar && !fine && std::abs(c - 0.5f) < kDetent;
  return snapToStep(snap ? 0.5f : c);
}

bool Knob::showMidiExpression() {
  auto* host = findParentComponentOfClass<MidiExpressionHost>();
  if (host == nullptr) return false;
  std::function<void()> group;
  if (onLongPress)
    group = [safe = juce::Component::SafePointer<Knob>(this)] {
      if (safe != nullptr && safe->onLongPress) safe->onLongPress();
    };
  return host->expressionPanel().showFor(*this, midiTarget, std::move(group));
}

// Mouse
void Knob::mouseDown(const juce::MouseEvent& e) {
  const bool touch = e.source.isTouch();
  if (isSecondaryPress(e)) {
    if (!e.mods.isShiftDown() && showMidiExpression()) return;
    forwardSecondaryPress(*this, e);
    return;
  }
  // A press takes the value over from a wheel burst still in flight, so the
  // gesture the drag brackets starts clean (and the readout stays up).
  if (wheelActive_) {
    wheelTimer_.cancel();
    endWheelBurst();
  }
  touchPress_ = touch;
  pressOrigin_ = e.position;
  pressTravelled_ = false;
  if (!faceBounds().contains(e.getPosition())) return;  // the label is a tap target only

  if (touch) {
    // Second tap of a double tap resets, and ends the gesture there: engaging
    // the drag as well would let the finger travel between the taps move the
    // value straight back off the default.
    const auto now = juce::Time::currentTimeMillis();
    const bool isDoubleTap = lastTapMs_ != 0 && now - lastTapMs_ < kDoubleTapMs &&
                             e.position.getDistanceFrom(lastTapPos_) < kDoubleTapSlop;
    lastTapMs_ = isDoubleTap ? 0 : now;  // a third tap starts a fresh pair
    lastTapPos_ = e.position;
    if (isDoubleTap && resetToDefault()) return;
    auto* host = findParentComponentOfClass<MidiExpressionHost>();
    if (onLongPress || (host && host->expressionPanel().available(midiTarget)))
      holdTimer_.start(kHoldMs, [this] {
        pressTravelled_ = true;  // a hold that fired is not a tap
        endDrag();
        if (!showMidiExpression() && onLongPress) onLongPress();
      });
  }

  // Alt/Option-click: reset to default. The drag still engages beneath,
  // which is harmless: releasing without moving stays at the default.
  if (!(e.mods.isAltDown() && resetToDefault())) live_ = emitted_ = value_;

  dragging_ = true;
  lastY_ = e.position.y;
  readoutTimer_.start(kReadoutShowMs, [this] { setReadoutVisible(true); });
  if (onDragStateChange) onDragStateChange(true);
}

void Knob::mouseDrag(const juce::MouseEvent& e) {
  if (!pressTravelled_ && e.position.getDistanceFrom(pressOrigin_) > kHoldSlop) {
    // A press that travels is a drag, not the first half of a double tap
    // (nor a hold, nor a label tap).
    pressTravelled_ = true;
    lastTapMs_ = 0;
    holdTimer_.cancel();
  }
  if (!dragging_) return;
  // Shift toggles fine mode live, including mid-drag. Coordinates are
  // already in design px (the root transform undoes the window scale), so
  // the same drag distance relative to the knob always covers the same range.
  const bool fine = e.mods.isShiftDown();
  const float sensitivity = fine ? kBaseSensitivity / kFineFactor : kBaseSensitivity;
  applyLive(live_ + (lastY_ - e.position.y) * sensitivity, fine);
  lastY_ = e.position.y;
}

void Knob::endDrag() {
  if (!dragging_) return;
  dragging_ = false;
  readoutTimer_.start(kReadoutHoldMs, [this] { setReadoutVisible(false); });
  if (onDragStateChange) onDragStateChange(false);
}

void Knob::mouseUp(const juce::MouseEvent& e) {
  holdTimer_.cancel();
  endDrag();
  // Touch route into the type-in editor: tap the label (double tap is taken
  // by the reset). Desktop keeps the double-click on the face and ignores
  // presses here.
  if (touchPress_ && !pressTravelled_ && editor_ == nullptr &&
      labelBounds().contains(pressOrigin_.toInt()) && labelBounds().contains(e.getPosition()))
    openEditor();
}

void Knob::mouseDoubleClick(const juce::MouseEvent& e) {
  // A touch double tap resets (see mouseDown); it must not also open the editor.
  if (e.source.isTouch() || isSecondaryPress(e) || !faceBounds().contains(e.getPosition())) return;
  endDrag();
  openEditor();
}

// Wheel
void Knob::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  // Not this knob's, so it goes on up to whatever scrolls around it:
  // - off the face: the component also covers the label slot (above the face
  //   for a block trim), which is a tap target, not a second value control;
  // - a sideways gesture (the dominant axis alone, as DragScroller reads it);
  // - a burst the lane began: it belongs to whatever was under the pointer
  //   when it started, so a pan that slides this knob under it must not edit.
  auto* scroller = scrollingScroller();
  if (!faceBounds().contains(e.getPosition()) || std::abs(wheel.deltaY) <= std::abs(wheel.deltaX) ||
      (scroller != nullptr && scroller->wheelBurstOwnedByOther(*this))) {
    juce::Component::mouseWheelMove(e, wheel);
    return;
  }
  // macOS momentum outlives the finger: the burst has ended by then, and a
  // value that keeps creeping after release is a bug, not a gesture.
  if (wheel.isInertial) return;
  // Never fight the field being typed into, or the drag that holds the value.
  if (editor_ != nullptr || dragging_) return;

  // A forward turn (away from the user) raises the value, as this knob's own
  // drag and arrow keys do. wheel::pixelsY is negative for one; with natural
  // scrolling the OS flips it, so undo that (as juce::Slider does): the knob
  // follows the hand, not the page.
  const float px = wheel::pixelsY(wheel);
  const float forward = wheel.isReversed ? px : -px;

  const bool detented = options_.steps && *options_.steps >= 2;
  // Shift refines a continuous knob only; a detented one has nothing finer than
  // its detents, as in keyPressed.
  const bool fine = e.mods.isShiftDown() && !detented;

  float target = live_;
  if (detented) {
    // One detent per notch whatever the event's magnitude; a fractional notch
    // carries, so a slow trackpad gesture still steps exactly once.
    const double unit = (options_.max - options_.min) / static_cast<double>(*options_.steps - 1);
    wheelNotch_ += static_cast<double>(forward) / kWheelPixelsPerNotch;
    // A click lands exactly on 1.0, but a trackpad sends fractions of one, so
    // the accumulator still has to reach a whole detent from an inexact sum:
    // treat a near-whole notch as whole.
    constexpr double kNotchEpsilon = 1.0e-3;
    const int notches = static_cast<int>(wheelNotch_ >= 0.0 ? wheelNotch_ + kNotchEpsilon
                                                            : wheelNotch_ - kNotchEpsilon);
    if (notches == 0) return;
    wheelNotch_ -= static_cast<double>(notches);
    // Step from the emitted value, which always sits on a detent; stepping
    // from the raw accumulator would emit twice, settling then stepping.
    target = emitted_ + static_cast<float>(unit * static_cast<double>(notches));
  } else {
    target = live_ + forward * kWheelSensitivity * (fine ? 1.0f / kFineFactor : 1.0f);
  }

  // Nothing to write (already at an end, or the notch lands on the detent the
  // knob is on): open no gesture, so wheeling against a hard stop stays silent.
  if (juce::exactlyEqual(effectiveValue(target, fine), emitted_)) return;

  if (scroller != nullptr) scroller->claimWheelBurst(*this);
  beginWheelBurst();
  applyLive(target, fine);
}

void Knob::beginWheelBurst() {
  if (!wheelActive_) {
    wheelActive_ = true;
    wheelNotch_ = 0.0;
    if (onDragStateChange) onDragStateChange(true);
  }
  setReadoutVisible(true);
  wheelTimer_.start(kWheelBurstMs, [this] { endWheelBurst(); });
}

void Knob::endWheelBurst() {
  if (!wheelActive_) return;
  wheelActive_ = false;
  wheelNotch_ = 0.0;
  if (onDragStateChange) onDragStateChange(false);
  // Linger like a key nudge, so the last value can be read after the burst.
  readoutTimer_.start(kKeyReadoutMs, [this] { setReadoutVisible(false); });
}

void Knob::visibilityChanged() {
  // A knob that goes away mid-burst must not leave the host inside an open
  // gesture. ParamBinding also closes one on destruction, but a hidden knob
  // can outlive its burst by a long time.
  if (!isVisible()) {
    wheelTimer_.cancel();
    endWheelBurst();
  }
}

// Keyboard / screen reader
void Knob::nudgeTo(float normalised) {
  if (dragging_) return;
  const float v = snapToStep(juce::jlimit(options_.min, options_.max, normalised));
  if (onDragStateChange) onDragStateChange(true);
  live_ = v;
  if (!juce::exactlyEqual(v, emitted_)) emit(v);
  if (onDragStateChange) onDragStateChange(false);
  setReadoutVisible(true);
  readoutTimer_.start(kKeyReadoutMs, [this] { setReadoutVisible(false); });
}

bool Knob::keyboardReset() {
  // The knob itself must hold focus: keys its type-in editor leaves
  // unhandled bubble up here.
  if (dragging_ || !options_.defaultValue || !hasKeyboardFocus(false)) return false;
  if (onDragStateChange) onDragStateChange(true);
  resetToDefault();
  if (onDragStateChange) onDragStateChange(false);
  setReadoutVisible(true);
  readoutTimer_.start(kKeyReadoutMs, [this] { setReadoutVisible(false); });
  help::announce("Reset to " + options_.scale->format(value_));
  return true;
}

bool Knob::keyPressed(const juce::KeyPress& key) {
  using KP = juce::KeyPress;
  if (key.isKeyCode(KP::upKey) || key.isKeyCode(KP::downKey))
    if (auto* menu = findParentComponentOfClass<Popover>()) return menu->keyPressed(key);
  // A detented knob steps one detent per press (fine has nothing to refine).
  const float step = options_.steps ? (options_.max - options_.min) / static_cast<float>(*options_.steps - 1)
                     : key.getModifiers().isShiftDown() ? kKeyStep / kFineFactor
                                                        : kKeyStep;
  if (key.isKeyCode(KP::upKey) || key.isKeyCode(KP::rightKey)) {
    nudgeTo(live_ + step);
  } else if (key.isKeyCode(KP::downKey) || key.isKeyCode(KP::leftKey)) {
    nudgeTo(live_ - step);
  } else if (key.isKeyCode(KP::homeKey)) {
    nudgeTo(options_.min);
  } else if (key.isKeyCode(KP::endKey)) {
    nudgeTo(options_.max);
  } else if (key == KP::returnKey) {
    openEditor();
  } else if (key.isKeyCode(KP::deleteKey) || key.isKeyCode(KP::backspaceKey)) {
    if (!keyboardReset()) return false;
  } else {
    return false;  // Space and the rest fall through to the host
  }
  return true;
}

namespace {
// The knob as a slider: its value in display units over the display range,
// read out with the unit ("-3.2 dB").
class KnobValue : public juce::AccessibilityValueInterface {
public:
  KnobValue(Knob& knob, const Knob::Options& options, std::function<void(float)> set)
      : knob_(knob), options_(options), set_(std::move(set)) {}

  bool isReadOnly() const override { return false; }
  double getCurrentValue() const override { return options_.scale->toDisplay(knob_.value()); }
  juce::String getCurrentValueAsString() const override { return options_.scale->format(knob_.value()); }
  void setValue(double display) override { set_(static_cast<float>(options_.scale->fromDisplay(display))); }
  void setValueAsString(const juce::String& text) override { setValue(text.getDoubleValue()); }
  AccessibleValueRange getRange() const override {
    const double lo = options_.scale->toDisplay(options_.min), hi = options_.scale->toDisplay(options_.max);
    return {{std::min(lo, hi), std::max(lo, hi)}, std::abs(hi - lo) * kKeyStep};
  }

private:
  Knob& knob_;
  const Knob::Options& options_;
  std::function<void(float)> set_;
};
}  // namespace

std::unique_ptr<juce::AccessibilityHandler> Knob::createAccessibilityHandler() {
  a11y::Spec spec;
  spec.role = juce::AccessibilityRole::slider;
  spec.interfaces.value = std::make_unique<KnobValue>(*this, options_, [this](float v) {
    if (isShowing()) grabKeyboardFocus();
    nudgeTo(v);
  });
  // A knob in a group with an advanced panel (the right-click / Shift+F10
  // target) offers it as the slider's menu: VoiceOver's VO+Shift+M, the
  // context-menu command of NVDA, JAWS and Narrator.
  handlerHasMenu_ = findParentComponentOfClass<SecondaryPressTarget>() != nullptr;
  if (handlerHasMenu_)
    spec.actions.addAction(juce::AccessibilityActionType::showMenu, [this] {
      if (auto* target = findParentComponentOfClass<SecondaryPressTarget>()) {
        if (isShowing()) grabKeyboardFocus();
        target->keyboardContextMenu();
      }
    });
  // The hint without the name it opens with, then the keys. Screen readers
  // only: the hint bar shows the whole hint.
  spec.help = [this] {
    auto text = help::spokenHelp(getTitle(), getHelpText());
    if (text.isNotEmpty() && !text.endsWithChar('.')) text << ".";
    text << " Arrows adjust, Shift for fine steps, Enter to type a value.";
    if (options_.defaultValue.has_value()) text << " Delete resets.";
    return text.trim();
  };
  return a11y::handler(*this, std::move(spec));
}

// Readout / editor
void Knob::setReadoutVisible(bool show) {
  if (readoutVisible_ == show) return;
  readoutVisible_ = show;
  repaint();
  syncReadout();
}

// Shows, updates or removes the floating readout for the current state. With
// no overlay host above (a bare knob in a test window) the readout is drawn
// in the label slot instead, cut at the column like any child.
void Knob::syncReadout() {
  const bool wanted = readoutVisible_ && editor_ == nullptr && isShowing();
  auto* host = wanted ? findParentComponentOfClass<OverlayHost>() : nullptr;
  if (host == nullptr || getWidth() <= 0) {
    readout_.reset();
    return;
  }
  if (readout_ == nullptr) readout_ = std::make_unique<Readout>();
  auto& overlay = host->overlayLayer();
  if (readout_->getParentComponent() != &overlay) overlay.addAndMakeVisible(*readout_);
  // Like a Popover: the label slot in overlay px, then the adopted scale
  // taken out and put back as a transform so the text renders at that scale.
  const auto slot = overlay.getLocalArea(this, labelBounds().toFloat());
  const float k = slot.getWidth() / static_cast<float>(getWidth());
  readout_->setTransform(juce::approximatelyEqual(k, 1.0f) ? juce::AffineTransform()
                                                            : juce::AffineTransform::scale(k));
  readout_->setBounds((slot / k).expanded(static_cast<float>(kLabelOverflow), 0.0f).toNearestInt());
  readout_->setText(options_.scale->format(value_));
}

void Knob::parentHierarchyChanged() {
  // Resolved once per reparent rather than on every wheel event: the wheel
  // handler consults it for burst ownership.
  scrollingAncestor_ = findParentComponentOfClass<DragScroller>();
  syncReadout();
  // Moved into (or out of) a group with an advanced panel after the handler
  // was built: rebuild it so the menu action matches.
  const bool hasMenu = findParentComponentOfClass<SecondaryPressTarget>() != nullptr;
  if (hasMenu != handlerHasMenu_) {
    handlerHasMenu_ = hasMenu;
    invalidateAccessibilityHandler();
  }
}

DragScroller* Knob::scrollingScroller() const {
  // Only ever stored from findParentComponentOfClass<DragScroller>() above.
  return static_cast<DragScroller*>(scrollingAncestor_.getComponent());
}

void Knob::openEditor() {
  if (editor_ != nullptr) return;
  editor_ = std::make_unique<TextField>();
  editor_->setFontSize(11.0f);
  editor_->setCornerRadius(4.0f);
  editor_->setPadding(0, 0, 0);
  editor_->setBackground(theme::kSurfaceRaised);
  editor_->setBorder(kEditorBorder);
  editor_->setJustification(juce::Justification::centred);
  editor_->setText(options_.scale->editText(value_));
  // Screen readers: "Threshold value", with the range the entry is clamped to.
  editor_->setAccessibleLabel(options_.label + " value");
  for (auto* child : editor_->getChildren())
    if (auto* text = dynamic_cast<juce::TextEditor*>(child))
      text->setDescription("From " + options_.scale->format(options_.min) + " to " +
                           options_.scale->format(options_.max) + ".");
  editor_->onEnter = [this] { commitEdit(); };
  editor_->onEscape = [this] { closeEditor(); };
  editor_->onBlur = [this] { commitEdit(); };
  addAndMakeVisible(*editor_);
  resized();
  // Opened from the keyboard, the knob gets the focus back when the entry
  // ends; opened with a click it never had it, and the host keeps its keys.
  editorReturnsFocus_ = hasKeyboardFocus(false);
  editor_->focus();
  repaint();
  syncReadout();  // the slot is the editor's now
}

void Knob::commitEdit() {
  if (editor_ == nullptr) return;
  const auto text = editor_->text().replace(",", ".").trim();
  // Screen readers hear why an entry didn't land as typed; for the pointer
  // a bad entry just closes the editor.
  juce::String spoken;
  if (text.isNotEmpty() && text.containsOnly("0123456789.-+eE")) {
    const double parsed = text.getDoubleValue();
    if (std::isfinite(parsed)) {
      const double wanted = options_.scale->fromDisplay(parsed);
      const double norm = juce::jlimit<double>(options_.min, options_.max, wanted);
      // Typed values keep the fine 1e-4 quantum; no centre detent (steps
      // still apply: a typed 2.4 semitones is 2).
      live_ = snapToStep(static_cast<float>(std::round(norm * 10000.0) / 10000.0));
      emit(live_);
      if (!std::isfinite(wanted) || wanted < options_.min || wanted > options_.max)
        spoken = "Limited to " + options_.scale->format(value_);
    } else {
      spoken = "Not a number";
    }
  } else if (text.isNotEmpty()) {
    spoken = "Not a number";
  }
  closeEditor();
  if (spoken.isNotEmpty()) help::announce(spoken);
}

void Knob::closeEditor() {
  if (editor_ == nullptr) return;
  const bool restoreFocus = editorReturnsFocus_ && editor_->hasKeyboardFocus(true);
  // Hiding the editor drops its focus, which would re-enter through onBlur:
  // detach first, delete once the stack has unwound.
  auto editor = std::move(editor_);
  editor->onBlur = nullptr;
  editor->onEnter = nullptr;
  editor->onEscape = nullptr;
  // JUCE hands a removed child's focus to its parent: drop it first, so an
  // entry opened with a click ends with nothing focused.
  if (!restoreFocus) editor->giveAwayKeyboardFocus();
  removeChildComponent(editor.get());
  auto* raw = editor.release();
  juce::MessageManager::callAsync([raw] { delete raw; });
  if (restoreFocus && isShowing()) grabKeyboardFocus();
  repaint();
  syncReadout();
}

// Painting
void Knob::resized() {
  // The editor is a value box the width of the face, centred: a knob
  // widened for its label (the deck columns) must not widen the box too.
  if (editor_ != nullptr)
    editor_->setBounds(labelBounds()
                           .withSizeKeepingCentre(juce::jmin(getWidth(), options_.size), kLabelSlot)
                           .expanded(0, kEditorOverflow));
}

void Knob::paint(juce::Graphics& g) {
  drawKnobFace(g, faceBounds().toFloat(), angleFor(options_.variant, value_),
               arcFromFor(options_.variant), options_.thumb == Thumb::primary
                                                  ? KnobTone::primary
                                                  : KnobTone::secondary);
  if (editor_ != nullptr || readout_ != nullptr) return;  // the slot is theirs

  // Idle labels are muted by default; pan-rail labels pass labelBright to
  // read as section titles. The readout is always white.
  const bool readout = readoutVisible_;
  const auto colour = readout || options_.labelBright ? theme::kWhite : theme::kGray;
  const auto text = readout ? options_.scale->format(value_) : options_.label;
  // Wide labels centre on the knob and overflow the column symmetrically.
  g.setFont(Fonts::sans(kLabelSize));
  g.setColour(colour);
  g.drawText(text, labelBounds().expanded(kLabelOverflow, 0), juce::Justification::centred, false);
}

}  // namespace t3k::ui
