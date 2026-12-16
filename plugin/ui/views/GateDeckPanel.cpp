#include "GateDeckPanel.h"

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/PillButton.h"

namespace t3k::ui {

namespace {

// Normalised defaults of the real-unit parameters (50 ms, 20 ms, 80 dB).
float releaseDefault() { return static_cast<float>(scales::gateReleaseMs().fromDisplay(50)); }
float holdDefault() { return static_cast<float>(scales::gateHoldMs().fromDisplay(20)); }
float rangeDefault() { return static_cast<float>(scales::gateRangeDb().fromDisplay(80)); }

// The stereo-image deck's padding and gap, with columns sized for this
// deck's longest label ("Release") instead of "Crossover": kWidth is the
// padding plus 3 columns and 2 gaps, inside the panel's 1px border.
constexpr int kPadTop = 14, kPadSide = 16, kPadBottom = 8;
constexpr int kSectionWidth = 64;
constexpr int kSectionGap = 18;

Knob::Options deckKnob(const char* label, const KnobScale& scale, float def, help::Key help) {
  Knob::Options o;
  o.label = label;
  o.size = theme::kKnobSizeSecondary;
  o.thumb = Knob::Thumb::secondary;
  o.scale = &scale;
  o.defaultValue = def;
  o.help = help;
  return o;
}

}  // namespace

class GateDeckPanel::LearnRow : public juce::Component, private juce::Timer {
public:
  static constexpr int kHeight = 88;

  LearnRow(Services& services, GateLearn& meter)
      : services_(services), meter_(meter), threshold_(services.backend, "gateThreshold"),
        input_(services.backend, "inputLevel") {
    primary_.setMetrics({14, 5, 13, 0});
    cancel_.setMetrics({12, 4, 13, 0});
    addChildComponent(primary_);
    addChildComponent(cancel_);
    primary_.onClick = [this] {
      if (request_ == 0) start();
      else if (preview_.state == GateLearn::State::ready) apply();
    };
    cancel_.onClick = [this] { reset(); };
    cancel_.setHelpText("Discard this measurement and keep the current gate threshold.");
    reset();
  }

  ~LearnRow() override { stop(); }

  void reset() {
    stop();
    show("Smart Noise Gate", "Mute strings for a 3 s noise check.", "Learn", false);
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::capText(g, title_, box.withY(9).withHeight(17), Fonts::sans(14, true), 14, theme::kWhite);
    paint::capText(g, detail_, box.withY(29).withHeight(16), Fonts::sans(13), 13, theme::kMuted);
    paint::hairlineH(g, 0, box.getRight(), box.getBottom() - 1, theme::kBorder);
  }

  void resized() override {
    const int centre = getWidth() / 2;
    constexpr int y = 65;
    if (cancel_.isVisible() && primary_.isVisible()) {
      cancel_.setCentrePosition(centre - 43, y);
      primary_.setCentrePosition(centre + 43, y);
    } else {
      cancel_.setCentrePosition(centre, y);
      primary_.setCentrePosition(centre, y);
    }
  }

private:
  void show(juce::String title, juce::String detail, const juce::String& action, bool speak = true) {
    title_ = std::move(title);
    detail_ = std::move(detail);
    const bool focused = hasKeyboardFocus(true);
    const bool preview = preview_.state == GateLearn::State::ready;
    primary_.setLabel(action);
    primary_.setName(action);
    primary_.setHelpText(preview ? title_ + ". " + detail_ + ". Change only the gate threshold."
                                 : "Measure input noise after input gain and before the gate for 3 seconds.");
    cancel_.setVisible(request_ != 0);
    primary_.setVisible(action.isNotEmpty());
    resized();
    if (focused && (preview || !hasKeyboardFocus(true)) && isShowing())
      (primary_.isVisible() ? primary_ : cancel_).grabKeyboardFocus();
    if (speak) help::announce(title_ + ". " + detail_);
    repaint();
  }

  void start() {
    // A queued keyboard click may arrive after the deck was dismissed.
    if (findParentComponentOfClass<OverlayHost>() == nullptr) return;
    originalThreshold_ = threshold_.normalised();
    originalInput_ = input_.normalised();
    const auto& chain = services_.chain.state();
    inputMode_ = chain.inputMode;
    stereo_ = chain.stereoEnabled;
    sampleRate_ = chain.sampleRate;
    started_ = juce::Time::getMillisecondCounter();
    request_ = meter_.start();
    show("Measuring input noise", "Keep strings muted until it finishes.", {});
    startTimer(100);
  }

  void stop() {
    stopTimer();
    meter_.cancel(request_);
    request_ = 0;
    preview_ = {};
  }

  void retry(const juce::String& title, const juce::String& detail) {
    stop();
    show(title, detail, "Try again");
  }

  bool settingsChanged() const {
    const auto& chain = services_.chain.state();
    return !juce::exactlyEqual(threshold_.normalised(), originalThreshold_) ||
           !juce::exactlyEqual(input_.normalised(), originalInput_) ||
           chain.inputMode != inputMode_ || chain.stereoEnabled != stereo_ ||
           !juce::exactlyEqual(chain.sampleRate, sampleRate_);
  }

  void timerCallback() override {
    if (settingsChanged()) return retry("Input or threshold changed", "Measure again with stable settings.");
    const auto result = meter_.poll(request_);
    using State = GateLearn::State;
    switch (result.state) {
      case State::listening:
        if (juce::Time::getMillisecondCounter() - started_ >= 5000)
          return retry("Audio timed out", "Check monitoring and start audio.");
        title_ = "Measuring noise   " + juce::String(result.windows * 100 / GateLearn::kWindows) + "%";
        repaint();
        return;
      case State::ready:
        stopTimer();
        preview_ = result;
        return show("Suggested threshold " + juce::String(result.thresholdDb) + " dB",
                    "Noise floor " + juce::String(result.floorDb) + " dBFS plus 9 dB", "Apply");
      case State::clipped: return retry("Input clipped", "Turn down the input gain.");
      case State::noSignal: return retry("No measurable noise", "Check your input and monitoring.");
      case State::unstable: return retry("Input level varied", "Mute strings and avoid movement.");
      case State::tooLoud: return retry("Input too loud", "Check gain and mute the strings.");
      case State::invalid: return retry("Invalid audio", "Check the audio device.");
      case State::idle: return retry("Measurement interrupted", "Check audio and try again.");
    }
  }

  void apply() {
    if (settingsChanged() || meter_.poll(request_).state != GateLearn::State::ready)
      return retry("Settings changed", "Measure again before applying.");
    const int db = preview_.thresholdDb;
    stop();
    threshold_.set(static_cast<float>(scales::gateDb().fromDisplay(db)));
    show("Threshold set to " + juce::String(db) + " dB",
         ParamBinding(services_.backend, "gateEnabled").boolValue()
             ? "Play softly to check sustain."
             : "Turn on Gate to hear the result.", "Learn");
  }

  Services& services_;
  GateLearn& meter_;
  ParamBinding threshold_, input_;
  PillButton primary_{"Learn", PillButton::Style::filled};
  PillButton cancel_{"Cancel", PillButton::Style::outline};
  juce::String title_, detail_;
  juce::uint32 started_ = 0;
  GateLearn::Request request_ = 0;
  GateLearn::Result preview_;
  float originalThreshold_ = 0, originalInput_ = 0;
  double sampleRate_ = 0;
  InputMode inputMode_ = InputMode::stereo;
  bool stereo_ = false;
};

GateDeckPanel::GateDeckPanel(Services& services)
    : services_(services),
      release_(services.backend, "gateRelease",
               deckKnob("Release", scales::gateReleaseMs(), releaseDefault(), help::Key::gateRelease)),
      hold_(services.backend, "gateHold",
            deckKnob("Hold", scales::gateHoldMs(), holdDefault(), help::Key::gateHold)),
      range_(services.backend, "gateRange",
             deckKnob("Range", scales::gateRangeDb(), rangeDefault(), help::Key::gateRange)) {
  for (auto* k : {&release_, &hold_, &range_}) addAndMakeVisible(*k);
  primaryOnly = true;          // right-click toggles the panel; don't dismiss on it
  dismissOnAnchorPress = true; // the anchor is the Gate knob, a control
  services_.prefs.addListener(this);
  prefChanged(UiPrefs::kAdvancedTools);
}

GateDeckPanel::~GateDeckPanel() { services_.prefs.removeListener(this); }

void GateDeckPanel::prefChanged(const juce::String& key) {
  if (key != UiPrefs::kAdvancedTools && key != UiPrefs::kShowGateLearn) return;
  const bool show = services_.prefs.getBool(UiPrefs::kAdvancedTools, false) &&
                    services_.prefs.getBool(UiPrefs::kShowGateLearn, false);
  auto* meter = show ? services_.backend.gateLearn() : nullptr;
  if (meter != nullptr && learn_ == nullptr) {
    learn_ = std::make_unique<LearnRow>(services_, *meter);
    addAndMakeVisible(*learn_);
  } else if (meter == nullptr && learn_ != nullptr) {
    if (learn_->hasKeyboardFocus(true) && release_.isShowing())
      release_.grabKeyboardFocus();
    learn_.reset();
  }
  setSize(kWidth, kHeight + (learn_ != nullptr ? LearnRow::kHeight : 0));
  if (isOpen()) reposition();
}

void GateDeckPanel::parentHierarchyChanged() {
  // Popover::close detaches from the overlay on every exit path, including
  // direct closes that don't run onDismiss (e.g. toggling the gate deck).
  if (!isOpen() && learn_ != nullptr) learn_->reset();
}

void GateDeckPanel::resetDeck(Backend& backend) {
  ParamBinding(backend, "gateRelease").set(releaseDefault());
  ParamBinding(backend, "gateHold").set(holdDefault());
  ParamBinding(backend, "gateRange").set(rangeDefault());
}

void GateDeckPanel::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);
}

void GateDeckPanel::resized() {
  auto content = contentBounds();
  if (learn_ != nullptr)
    learn_->setBounds(content.removeFromTop(LearnRow::kHeight).reduced(kPadSide, 0));
  content.removeFromTop(kPadTop);
  content.removeFromBottom(kPadBottom);
  content.reduce(kPadSide, 0);

  // Each knob takes its column's full width so its nowrap label can
  // overflow the face symmetrically ("Release" is wider than a 36px knob).
  const int height = Knob::heightFor(theme::kKnobSizeSecondary);
  int i = 0;
  for (auto* k : {&release_, &hold_, &range_}) {
    k->setBounds(content.getX() + i * (kSectionWidth + kSectionGap),
                 content.getBottom() - height + Knob::kEditorOverflow, kSectionWidth, height);
    ++i;
  }
}

}  // namespace t3k::ui
