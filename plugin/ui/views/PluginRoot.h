// Top-level native UI (port of Plugin.tsx): header, meters + chain (or the
// tuner takeover), faceplate (the tone browser and the sign-in screen take
// over both), hint bar, and the overlay layer for popovers, the toast,
// banners and modals. Laid out in design space
// (1024 x 578 + chrome strips); the shell scales the whole thing.
//
// The 578 is the core's minimum. A window taller than its width calls for
// hands the surplus to the root as a stretch (setStretch, from the shell's
// WindowFit): the content column between header and faceplate grows by it,
// and the screens in the column keep their titles under the header and
// centre what is below them in the room (the chain lanes, a block's card)
// or fill it (the tone browser, Settings, the tuner). Header, faceplate and
// chrome strips keep their heights, so at stretch 0 nothing differs from
// the fixed design.
//
// The chrome strips grow the window instead of squishing the 578px core, so
// the banner's arrival is choreographed against the window resize
// (useChromeChoreography) so the content column moves once, not twice:
//
//   hidden --banner appears--> waiting: the window grows first (the new
//     space is at the bottom edge, black on black; content stays put)
//   waiting --viewport grew (or 400ms)--> shown: the banner takes the top
//     strip, moving the content column down into the space the window
//     already has
//   shown --banner clears--> hidden: the strip goes and the window shrinks.
//
// Keyboard focus is the keyboard user's alone (plugin/docs/native-ui.md 5.8a).
// Nothing is focused by default and no click or touch focuses a control, so
// with the mouse every key the UI does not claim reaches the host through
// NativeEditor. Tab enters the screen in front; from there a control keeps
// focus until Escape or a press elsewhere, and a screen, menu or dialog
// opened from a focused control takes focus and hands it back on close.
// In the standalone app the metronome takes Space instead of the host.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "AppBanner.h"
#include "Faceplate.h"
#include "HintBar.h"
#include "MainScreen.h"
#include "PluginHeader.h"
#include "SignInScreen.h"
#include "ToastView.h"
#include "MetronomeView.h"
#include "TunerView.h"
#include "browser/ToneBrowser.h"
#include "core/DelayedCall.h"
#include "modals/AudioSearchModal.h"
#include "modals/ConnectionModal.h"
#include "modals/UpdateNotice.h"
#include "settings/SettingsScreen.h"
#include "services/Services.h"
#include "widgets/Accessible.h"
#include "widgets/Popover.h"

namespace t3k::ui {

class PluginRoot : public juce::Component,
                   public OverlayHost,
                   private HintBus::Listener,
                   private BannerStore::Listener,
                   private ConnectionGate::Listener,
                   private UpdateCheck::Listener,
                   private ToneSession::Listener,
                   private Backend::Listener,
                   private juce::ComponentListener {
public:
  // A host may refuse or delay the resize; show the banner anyway after a beat.
  static constexpr int kBannerWaitMs = 400;

  explicit PluginRoot(Services& services);
  ~PluginRoot() override;

  // Current design-space height: the core, its stretch and whatever chrome
  // strips show.
  int designHeight() const { return getHeight(); }

  // Design px the content column grows by beyond the core height (see the
  // header). The shell sets it from the window it has; 0 is the design.
  void setStretch(int px);
  int stretch() const { return stretch_; }

  Services& services() { return services_; }
  juce::Component& overlayLayer() override { return overlay_; }
  // Everything under the overlay layer, for the modals' blurred scrims.
  juce::Image snapshotBeneathOverlay(float scale);

  // The tuner takeover replaces the meters + chain band; the pitch
  // detector runs only while it is up.
  void setTunerShown(bool shown);
  bool tunerShown() const { return tuner_ != nullptr; }
  // The metronome takeover takes the same band; the tuner and it exclude each other.
  void setMetronomeShown(bool shown);
  bool metronomeShown() const { return metronome_ != nullptr; }
  // The tone browser takeover covers everything under the header (meters,
  // chain and faceplate); mounted only while open. A tuner opened over it
  // hides it until the tuner closes.
  void setBrowserShown(bool shown);
  bool browserShown() const { return browser_ != nullptr; }
  // The sign-in screen takes the same slot for as long as a sign-in is in
  // flight (it follows the session's AuthFlow), over the browser when that
  // is what started it, so the browser is there again on return.
  bool signInShown() const { return signIn_ != nullptr; }

  // The Settings takeover covers the whole window (chrome strips included)
  // under the overlay layer; mounted only while open. Banner actions and the
  // account menu land on System (setup first); hosted builds have one page.
  void openSettings(SettingsScreen::Tab tab = SettingsScreen::Tab::system);
  void closeSettings();
  SettingsScreen* settings() { return settings_.get(); }

  void paint(juce::Graphics& g) override;
  void resized() override;
  void parentHierarchyChanged() override;
  // Escape closes the screen in front (Settings, the tuner, the sign-in
  // screen, the tone browser, a block's card) by its own Back / Close path
  // and hands focus back to what opened it; with none open it drops a
  // focused control's focus. A text field, a popover and a dialog take
  // their own Escape first.
  bool keyPressed(const juce::KeyPress& key) override;
  std::unique_ptr<juce::ComponentTraverser> createKeyboardFocusTraverser() override;

private:
  enum class BannerPhase { hidden, waiting, shown };

  void hintChanged() override;
  void bannerChanged() override;
  void connectionProblemChanged() override;
  void updateNoticeChanged() override;
  void sessionChanged() override;
  void authFlowChanged() override;
  void tunerToggleRequested() override;
  void componentMovedOrResized(juce::Component& parent, bool moved, bool resized) override;
  // Modals stack in the overlay layer (Plugin.tsx z-order): the tone
  // browser's Search by Audio dialog, the update notice, then the
  // connection modal on top, all above popovers and the toast.
  template <typename Modal, typename... Args>
  std::unique_ptr<Modal> openModal(Args&&... args);
  void restackModals();
  ModalLayer* frontModal() const;
  // The tone browser's Search by Audio dialog. It lives only while the
  // browser is up and a session exists; its result goes to the browser.
  void openAudioSearch();
  void closeAudioSearch();
  // Manual screen-reader QA only (T3K_DIALOG_PREVIEW=1): sample dialogs.
  enum class DialogPreview { update, offline, insecure };
  bool previewDialogKey(const juce::KeyPress& key);
  void previewDialog(DialogPreview kind);
  void updateChromeHeight();
  // Our own size: the core, the stretch and the chrome strips showing.
  void applyDesignSize();
  // Banner phase machine.
  bool viewportFits() const;
  void bannerShow();
  void handleBannerAction(BannerAction action);
  // Top-bar actions whose effect lands on the main screen leave the tuner
  // and metronome first so the result is visible.
  void closeBandViewsThen(const std::function<void()>& fn);
  // Loading a preset / resetting replaces the chain: leave any takeover.
  void showChainThen(const std::function<void()>& fn);
  void logout();
  // Which of main screen, faceplate, browser and sign-in screen show under
  // the takeovers.
  void syncTakeovers();
  void blurMetronome();  // no metronome focus under Settings or a modal
  // The Settings page when it is open and nothing modal sits over it: the
  // Tab cycle to enter with nothing focused.
  SettingsScreen* settingsInFront() const;
  // The screen in front's main scroller (the Settings page, the browser's
  // results, a block's detail column, the chain lane), where the scroll
  // keys go with nothing focused; none under a modal or on a screen that
  // does not scroll.
  DragScroller* frontScroller();
  // Period and comma move between groups of controls
  // (widgets/AccessibleGroup.h) on the screen in front, once a control has
  // focus. With nothing focused they are the host's, like every other
  // printable key (WCAG 2.1.4).
  bool moveToGroup(bool forward);
  // Focus is in a text field, a menu or deck, or a dialog is up: a key that
  // bubbles out of it is not the screen's.
  bool keysBelongElsewhere(const juce::Component& focused) const;
  // Escape's close: the screen in front, by its Back / Close path. False
  // when none is open.
  bool closeFrontScreen();
  // The banner's copy as its description and its buttons', so it can be
  // read again after the one-time announcement.
  void describeBanner(const BannerSpec& spec);

  // What had keyboard focus when a dialog, Settings, the tone browser or
  // the sign-in screen opened, to hand it back on close. Empty after a
  // mouse or touch open, which then leaves focus alone.
  a11y::FocusReturn modalOpener_, settingsOpener_, browserOpener_, signInOpener_;
  // A sign-in started here and not yet announced as landed.
  bool announceSignIn_ = false;
  Services& services_;
  PluginHeader header_;
  HintBar hintBar_;
  MainScreen main_;  // meters + chain gallery
  std::unique_ptr<ToneBrowser> browser_;
  std::unique_ptr<SignInScreen> signIn_;
  std::unique_ptr<TunerView> tuner_;
  std::unique_ptr<MetronomeView> metronome_;
  std::unique_ptr<SettingsScreen> settings_;
  Faceplate faceplate_;
  AppBanner banner_;
  juce::Component overlay_;
  ToastView toast_;
  std::unique_ptr<AudioSearchModal> audioSearch_;
  std::unique_ptr<UpdateNotice> updateNotice_;
  std::unique_ptr<ConnectionModal> connectionModal_;
  HintTracker hintTracker_;
  PointerTracker pointerTracker_;
  bool hintsVisible_ = true;
  int stretch_ = 0;

  BannerPhase bannerPhase_ = BannerPhase::hidden;
  DelayedCall bannerWait_;
  juce::Component* watchedParent_ = nullptr;

  // The focus rules a browser has and JUCE lacks. Keys with nothing
  // focused go to the window's component, which we are inside of, not
  // above, so Tab-from-nothing and the scroll keys for the screen in
  // front's scroller listen on the window. Pointer presses on unrelated
  // controls release keyboard focus so transport keys can reach the host.
  class FocusPolicy : public juce::KeyListener, public juce::MouseListener {
  public:
    explicit FocusPolicy(PluginRoot& root) : root_(root) {}
    bool keyPressed(const juce::KeyPress& key, juce::Component*) override;
    bool keyStateChanged(bool isKeyDown, juce::Component*) override;
    void mouseDown(const juce::MouseEvent& event) override;

  private:
    PluginRoot& root_;
#if JUCE_WINDOWS
    bool applicationsKeyDown_ = false;  // Windows reports the key as a state
#endif
  };
  FocusPolicy focusPolicy_{*this};
  juce::Component::SafePointer<juce::Component> keyWindow_;
};

}  // namespace t3k::ui
