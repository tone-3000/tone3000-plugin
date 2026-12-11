#include "PluginHeader.h"

#include "core/Brand.h"
#include "core/CustomIcons.h"
#include "core/Design.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

namespace {
constexpr int kPadX = 24;
constexpr int kGroupGap = 40;  // between header items
constexpr int kPairGap = 16;   // tight pairs (undo/redo)
constexpr int kLogoWidth = 160;
constexpr int kLogoHeight = 24;  // 160 * 32 / 210, rounded like the browser
}  // namespace

// The wordmark links to tone3000.com.
class PluginHeader::LogoLink : public Clickable {
public:
  LogoLink() : Clickable({}) {
    setTitle("TONE3000");  // tone3000.com, to a screen reader
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    onClick = [] { juce::URL("https://www.tone3000.com").launchInDefaultBrowser(); };
  }
  void paintButton(juce::Graphics& g, bool, bool) override {
    Brand::drawLogo(g, getLocalBounds().toFloat());
  }
};

PluginHeader::PluginHeader(Services& services)
    : services_(services),
      logo_(std::make_unique<LogoLink>()),
      presetBar_(services),
      tuner_(custom_icons::kTuningFork, 28, 18),
      metronome_(custom_icons::kMetronome, 28, 18),
      metronomeRunning_(services.backend, "metronomeEnabled") {
  addAndMakeVisible(*logo_);
  addAndMakeVisible(presetBar_);

  stereo_.onToggle = [this](bool stereo) {
    if (onStereoToggle) onStereoToggle(stereo);
  };
  tools_.addAndMakeVisible(stereo_);

  tuner_.setHelpText(help::text(help::Key::tuner));
  tuner_.setFillWhenActive(true);
  tuner_.onClick = [this] {
    if (onToggleTuner) onToggleTuner(!tunerShown_);
  };
  tools_.addAndMakeVisible(tuner_);

  metronome_.setHelpText(help::text(help::Key::metronome));
  metronome_.setActive(true);
  metronome_.onClick = [this] {
    if (onToggleMetronome) onToggleMetronome(!metronomeShown_);
  };
  metronomeRunning_.onChange = [this] { syncMetronomeButton(); };
  tools_.addAndMakeVisible(metronome_);
  syncMetronomeButton();

  undo_.setHelpText(help::text(help::Key::undo));
  undo_.onClick = [this] {
    if (onUndo) onUndo();
  };
  redo_.setHelpText(help::text(help::Key::redo));
  redo_.onClick = [this] {
    if (onRedo) onRedo();
  };
  tools_.addAndMakeVisible(undo_);
  tools_.addAndMakeVisible(redo_);

  account_.onOpenSettings = [this] {
    if (onOpenSettings) onOpenSettings();
  };
  account_.onLogin = [this] {
    if (onLogin) onLogin();
  };
  account_.onLogout = [this] {
    if (onLogout) onLogout();
  };
  tools_.addAndMakeVisible(account_);
  addAndMakeVisible(tools_);

  // Left to right, as the bar reads (JUCE would sort by top edge first).
  logo_->setExplicitFocusOrder(1);
  presetBar_.setExplicitFocusOrder(2);
  tools_.setExplicitFocusOrder(3);
  int order = 1;
  for (juce::Component* c : std::initializer_list<juce::Component*>{&stereo_, &tuner_, &metronome_, &undo_, &redo_, &account_})
    c->setExplicitFocusOrder(order++);

  services_.chain.addListener(this);
  services_.session.addListener(this);
  sessionChanged();
  chainChanged(services_.chain.state());
  setTunerShown(false);
  setSize(design::kWidth, kHeight);
}

PluginHeader::~PluginHeader() {
  services_.session.removeListener(this);
  services_.chain.removeListener(this);
}

void PluginHeader::sessionChanged() {
  const auto& session = services_.session;
  account_.setAuthenticated(session.authenticated());
  const auto user = session.user();
  account_.setDisplayName(user ? user->name() : juce::String());
  const auto url = user ? user->avatarUrl : juce::String();
  if (url == avatarUrl_ && (url.isNotEmpty() || !session.authenticated())) return;
  avatarUrl_ = url;
  account_.setAvatar(services_.images, url);
}

void PluginHeader::setTunerShown(bool shown) {
  tunerShown_ = shown;
  // Lit + HIGHLIGHT fill while the tuner is up; the icon itself stays white.
  tuner_.setActive(true);
  tuner_.setFillWhenActive(shown);
}

void PluginHeader::setMetronomeShown(bool shown) {
  metronomeShown_ = shown;
  syncMetronomeButton();
}

// Lit while the click runs or the view is up, so it reads with the panel closed.
void PluginHeader::syncMetronomeButton() {
  metronome_.setFillWhenActive(metronomeRunning_.boolValue() || metronomeShown_);
}

void PluginHeader::chainChanged(const ChainState& state) {
  undo_.setEnabled(state.canUndo);
  redo_.setEnabled(state.canRedo);
  stereo_.setStereoEnabled(state.stereoEnabled);
}

void PluginHeader::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  paint::hairlineH(g, 0, static_cast<float>(getWidth()), static_cast<float>(getHeight() - 1),
                   theme::kBorder);
}

void PluginHeader::resized() {
  // The 1px bottom border is inside the 64px box; items centre in the 63px
  // content row like the flex container did.
  auto area = getLocalBounds().withTrimmedBottom(1).reduced(kPadX, 0);
  // 31.5 in the browser; rounding up puts even-height boxes where the
  // browser's anti-aliased edges land.
  const int cy = (area.getHeight() + 1) / 2;
  auto place = [&](juce::Component& c, int right) {
    c.setBounds(right - c.getWidth(), cy - c.getHeight() / 2, c.getWidth(), c.getHeight());
    return c.getX();
  };

  logo_->setBounds(area.getX(), cy - kLogoHeight / 2, kLogoWidth, kLogoHeight);
  tools_.setBounds(getLocalBounds());  // placed in header coordinates, then fitted

  // Right group, laid out from the right edge: account · undo/redo · metronome/tuner ·
  // stereo · presets, 40px apart (16px inside the undo/redo pair).
  int x = place(account_, area.getRight()) - kGroupGap;
  x = place(redo_, x) - kPairGap;
  x = place(undo_, x) - kGroupGap;
  x = place(metronome_, x) - kPairGap;
  x = place(tuner_, x) - kGroupGap;
  x = place(stereo_, x) - kGroupGap;
  tools_.fitToChildren();
  place(presetBar_, x);
}

}  // namespace t3k::ui
