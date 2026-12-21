#include "PluginRoot.h"

#include "core/Design.h"
#include "core/Help.h"
#include "core/NoDefaultFocus.h"
#include "core/Theme.h"
#include "widgets/Accessible.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

namespace {
// The toast floats 24px above the faceplate (Faceplate.tsx PLATE_HEIGHT),
// or above the column's foot while a takeover covers the faceplate.
constexpr int kToastGap = 24;

bool envFlag(const char* name) { return juce::SystemStats::getEnvironmentVariable(name, "") == "1"; }
bool dialogPreviewEnabled() {
  static const bool enabled = envFlag("T3K_DIALOG_PREVIEW");
  return enabled;
}
}  // namespace

PluginRoot::PluginRoot(Services& services)
    : services_(services),
      header_(services),
      hintBar_(services),
      main_(services),
      faceplate_(services),
      toast_(services.toast),
      hintTracker_(services.hints, *this),
      pointerTracker_(services.pointer, *this) {
  setOpaque(true);
  setFocusContainerType(FocusContainerType::keyboardFocusContainer);
  // Read when a screen reader enters the plugin.
  setDescription("With a control focused, period and comma move to the next and previous group of controls.");

  header_.onToggleTuner = [this](bool show) { setTunerShown(show); };
  header_.onStereoToggle = [this](bool stereo) {
    closeTunerThen([&] { services_.chain.setStereoMode(stereo); });
  };
  header_.onUndo = [this] { closeTunerThen([&] { services_.chain.undo(); }); };
  header_.onRedo = [this] { closeTunerThen([&] { services_.chain.redo(); }); };
  header_.presetBar().beforeSave = [this] { closeTunerThen({}); };
  header_.presetBar().beforeLoad = [this] { showChainThen({}); };
  header_.presetBar().onReset = [this] { showChainThen([&] { services_.chain.resetToDefault(); }); };

  banner_.onAction = [this](BannerAction action) { handleBannerAction(action); };
  a11y::makeGroup(banner_, "Alert");
  banner_.onDismiss = [this](const juce::String& id) { services_.banners.dismiss(id); };

  // Network-dependent entry points pass the connection gate first.
  // A plain login lands back on the chain. One sign-in at a time: the
  // header stays live over the sign-in screen, so a second press is not a
  // second browser tab.
  header_.onLogin = [this] {
    if (signInShown()) return;
    services_.connection.requireConnection([this] { services_.session.login(ToneSession::LoginIntent::plain); });
  };
  header_.onLogout = [this] { logout(); };

  // The add / swap browse flows: + and ⇄ open the tone browser through the
  // load flow, which remembers the target slot or block for the pick.
  main_.chainScreen().onSelectTone = [this](ChainSide side, const std::string& id) {
    services_.loadFlow.select(side, id);
  };
  services_.loadFlow.onShowBrowser = [this](bool show) { setBrowserShown(show); };
  // A browse-intent login (a sign-in CTA inside the browser) comes back to
  // the browser.
  services_.session.onAuthenticated = [this] { setBrowserShown(true); };

  header_.onOpenSettings = [this] { openSettings(); };
  header_.onOpenLive = [this] { openLive(); };

  addAndMakeVisible(header_);
  addAndMakeVisible(main_);
  addAndMakeVisible(faceplate_);
  addChildComponent(hintBar_);
  addChildComponent(banner_);

  // Popovers, toast and modals sit above everything; the layer itself is
  // click-through.
  overlay_.setInterceptsMouseClicks(false, true);
  addAndMakeVisible(overlay_);
  overlay_.addChildComponent(toast_);

  addMouseListener(&focusPolicy_, true);
  services_.hints.addListener(this);
  services_.banners.addListener(this);
  services_.connection.addListener(this);
  services_.updates.addListener(this);
  services_.session.addListener(this);
  services_.backend.addListener(this);
  hintsVisible_ = services_.hints.enabled();
  updateChromeHeight();
  bannerChanged();
  connectionProblemChanged();
  updateNoticeChanged();
  authFlowChanged();
  sessionChanged();
  // Queued after the initial store notifications so the sample is present
  // when the host first hands keyboard focus to this editor.
  if (dialogPreviewEnabled() && envFlag("T3K_DIALOG_PREVIEW_ON_OPEN")) {
    juce::MessageManager::callAsync([self = juce::Component::SafePointer(this)] {
      if (self != nullptr) self->previewDialog(DialogPreview::update);
    });
  }
}

PluginRoot::~PluginRoot() {
  removeMouseListener(&focusPolicy_);
  if (keyWindow_ != nullptr) keyWindow_->removeKeyListener(&focusPolicy_);
  services_.session.onAuthenticated = nullptr;
  services_.loadFlow.onShowBrowser = nullptr;
  if (watchedParent_ != nullptr) watchedParent_->removeComponentListener(this);
  services_.backend.removeListener(this);
  services_.session.removeListener(this);
  services_.updates.removeListener(this);
  services_.connection.removeListener(this);
  services_.banners.removeListener(this);
  services_.hints.removeListener(this);
}

// Modals
juce::Image PluginRoot::snapshotBeneathOverlay(float scale) {
  juce::Image image(juce::Image::ARGB, juce::jmax(1, juce::roundToInt(getWidth() * scale)),
                    juce::jmax(1, juce::roundToInt(getHeight() * scale)), true);
  juce::Graphics g(image);
  g.addTransform(juce::AffineTransform::scale(scale));
  g.fillAll(theme::kBlack);
  for (auto* child : getChildren()) {
    if (child == &overlay_ || !child->isVisible()) continue;
    g.saveState();
    g.setOrigin(child->getPosition());
    child->paintEntireComponent(g, true);
    g.restoreState();
  }
  return image;
}

template <typename Modal, typename... Args>
std::unique_ptr<Modal> PluginRoot::openModal(Args&&... args) {
  if (frontModal() == nullptr && !modalOpener_.remembered()) modalOpener_.remember(*this);
  auto modal = std::make_unique<Modal>([this](float scale) { return snapshotBeneathOverlay(scale); },
                                       std::forward<Args>(args)...);
  modal->setBounds(getLocalBounds());
  overlay_.addAndMakeVisible(*modal);
  return modal;
}

void PluginRoot::restackModals() {
  if (audioSearch_) audioSearch_->toFront(false);
  if (updateNotice_) updateNotice_->toFront(false);
  if (connectionModal_) connectionModal_->toFront(false);
  // The dialog in front holds the keyboard while it is up; when the last
  // one goes, focus returns to the control it opened over.
  if (connectionModal_ && updateNotice_) updateNotice_->releaseFocus();
  if (audioSearch_ && (connectionModal_ || updateNotice_)) audioSearch_->releaseFocus();
  if (auto* top = frontModal()) top->takeFocus();
  else modalOpener_.restore();
}

ModalLayer* PluginRoot::frontModal() const {
  if (connectionModal_) return connectionModal_.get();
  if (updateNotice_) return updateNotice_.get();
  return audioSearch_.get();
}

// The dialog's own buttons close it, so it goes on the next message-loop
// turn rather than under their feet.
void PluginRoot::openAudioSearch() {
  if (audioSearch_ != nullptr || browser_ == nullptr || !services_.session.authenticated()) return;
  auto modal = openModal<AudioSearchModal>(services_);
  const auto close = [self = juce::Component::SafePointer(this)] {
    juce::MessageManager::callAsync([self] {
      if (self != nullptr) self->closeAudioSearch();
    });
  };
  modal->onDismiss = close;
  modal->onSearch = [self = juce::Component::SafePointer(this), close](AudioSearch search) {
    if (self != nullptr && self->browser_ != nullptr) self->browser_->startAudioSearch(std::move(search));
    close();
  };
  audioSearch_ = std::move(modal);
  restackModals();
}

void PluginRoot::closeAudioSearch() {
  if (audioSearch_ == nullptr) return;
  audioSearch_.reset();
  restackModals();
}

// Sample dialogs for the manual screen-reader checks in a real host
// (testbed/accessibility.md), off unless the process was started with
// T3K_DIALOG_PREVIEW=1: Ctrl+Alt+Shift+U / O / S. No version endpoint,
// download, retry or saved snooze.
bool PluginRoot::previewDialogKey(const juce::KeyPress& key) {
  const auto mods = key.getModifiers();
  if (!mods.isCtrlDown() || !mods.isAltDown() || !mods.isShiftDown() || !dialogPreviewEnabled()) return false;
  if (key.isKeyCode('U')) previewDialog(DialogPreview::update);
  else if (key.isKeyCode('O')) previewDialog(DialogPreview::offline);
  else if (key.isKeyCode('S')) previewDialog(DialogPreview::insecure);
  else return false;
  return true;
}

void PluginRoot::previewDialog(DialogPreview kind) {
  if (frontModal() != nullptr) return;
  const auto close = [self = juce::Component::SafePointer(this)] {
    juce::MessageManager::callAsync([self] {
      if (self == nullptr) return;
      self->updateNotice_.reset();
      self->connectionModal_.reset();
      self->restackModals();
    });
  };
  if (kind == DialogPreview::update) {
    auto modal = openModal<UpdateNotice>(UpdateInfo{"0.0.0-test",
        "<p>This is an accessibility test. No update is required. Tab through the buttons, then press Escape to close.</p>", ""});
    modal->onRemindLater = [close](int) { close(); };
    updateNotice_ = std::move(modal);
  } else {
    auto modal = openModal<ConnectionModal>(
        kind == DialogPreview::offline ? ConnectionGate::Problem::offline : ConnectionGate::Problem::insecure, false);
    modal->onDismiss = close;
    modal->onRetry = close;
    connectionModal_ = std::move(modal);
  }
  restackModals();
}

// The sign-in screen is up exactly while the flow is not idle; the screen
// itself follows the phase moves. Posted: the change arrives from inside
// the button handler that started it.
void PluginRoot::authFlowChanged() {
  juce::MessageManager::callAsync([self = juce::Component::SafePointer(this)] {
    if (self == nullptr) return;
    const bool inFlight = self->services_.session.authFlow().phase != ToneSession::AuthFlow::Phase::idle;
    if (inFlight == self->signInShown()) return;
    if (inFlight) {
      self->signInOpener_.remember(*self);
      self->announceSignIn_ = !self->services_.session.authenticated();
      self->signIn_ = std::make_unique<SignInScreen>(self->services_);
      // Right above the browser when there is one (it is where a browse
      // sign-in returns to), else above the faceplate; under a tuner,
      // Settings and the overlay.
      juce::Component* below = self->browser_ ? static_cast<juce::Component*>(self->browser_.get())
                                              : static_cast<juce::Component*>(&self->faceplate_);
      self->addChildComponent(*self->signIn_, self->getIndexOfChildComponent(below) + 1);
      self->services_.hints.setHover({});
    } else {
      const bool focusInside = self->signIn_->hasKeyboardFocus(true);
      if (self->services_.session.authenticated()) self->sessionChanged();  // announces the landing
      self->signIn_.reset();
      self->syncTakeovers();
      self->resized();
      // The keyboard was on the page: back to what opened it (a control the
      // page covered shows again only now), else the account button, which
      // now reads as signed in.
      if (focusInside && !self->signInOpener_.restore()) self->header_.focusAccount();
      self->signInOpener_.forget();
      return;
    }
    self->syncTakeovers();
    self->resized();
    // Into the page as it opens, when the keyboard was in the plugin.
    if (self->signInOpener_.remembered() && self->signIn_ != nullptr) a11y::focusFirst(*self->signIn_);
  });
}

// A sign-in started here speaks its landing once (the account button's own
// description follows the session in PluginHeader).
void PluginRoot::sessionChanged() {
  if (!services_.session.authenticated()) closeAudioSearch();  // it needs the session
  if (!announceSignIn_ || !services_.session.authenticated()) return;
  announceSignIn_ = false;
  const auto user = services_.session.user();
  help::announce(user && user->name().isNotEmpty() ? "Signed in as " + user->name() : juce::String("Signed in"));
}

// Store changes arrive from inside a modal's own button handler, so the
// modal is rebuilt on the next message-loop turn rather than under its feet.
void PluginRoot::connectionProblemChanged() {
  juce::MessageManager::callAsync([self = juce::Component::SafePointer(this)] {
    if (self == nullptr) return;
    if (self->live_) return;
    const auto& problem = self->services_.connection.problem();
    self->connectionModal_.reset();
    if (!problem) { self->restackModals(); return; }
    auto& s = self->services_;
    auto modal = self->openModal<ConnectionModal>(*problem, s.backend.canOpenDateTimeSettings());
    modal->onRetry = [&s] { s.connection.retry(); };
    modal->onDismiss = [&s] { s.connection.dismiss(); };
    modal->onOpenDateTimeSettings = [&s] { s.backend.openDateTimeSettings(); };
    self->connectionModal_ = std::move(modal);
    self->restackModals();
  });
}

void PluginRoot::updateNoticeChanged() {
  juce::MessageManager::callAsync([self = juce::Component::SafePointer(this)] {
    if (self == nullptr) return;
    if (self->live_) return;
    const auto& notice = self->services_.updates.notice();
    self->updateNotice_.reset();
    if (!notice) { self->restackModals(); return; }
    auto& s = self->services_;
    auto modal = self->openModal<UpdateNotice>(*notice);
    modal->onRemindLater = [&s](int days) { s.updates.remindLater(days); };
    self->updateNotice_ = std::move(modal);
    self->restackModals();
  });
}

void PluginRoot::hintChanged() {
  if (hintsVisible_ == services_.hints.enabled()) return;
  hintsVisible_ = services_.hints.enabled();
  updateChromeHeight();
}

void PluginRoot::updateChromeHeight() {
  const int hintExtra = hintsVisible_ ? design::kHintHeight : 0;
  const int bannerExtra = bannerPhase_ != BannerPhase::hidden ? AppBanner::kHeight : 0;
  hintBar_.setVisible(hintsVisible_ && !live_);
  applyDesignSize();
  services_.shell.setExtraContentHeight(bannerExtra + hintExtra, hintExtra);
}

void PluginRoot::setStretch(int px) {
  px = juce::jlimit(0, design::kMaxStretch, px);
  if (px == stretch_) return;
  stretch_ = px;
  applyDesignSize();
}

void PluginRoot::applyDesignSize() {
  const int hintExtra = hintsVisible_ ? design::kHintHeight : 0;
  const int bannerExtra = bannerPhase_ != BannerPhase::hidden ? AppBanner::kHeight : 0;
  setSize(design::kWidth, design::kHeight + stretch_ + bannerExtra + hintExtra);
}

// Banner choreography
void PluginRoot::bannerChanged() {
  const auto& active = services_.banners.active();
  if (active) {
    switch (bannerPhase_) {
      case BannerPhase::hidden:
        // From cold the window has to grow first; show once it has.
        bannerPhase_ = BannerPhase::waiting;
        banner_.setSpec(*active);
        describeBanner(*active);
        updateChromeHeight();
        if (viewportFits()) {
          bannerShow();
        } else {
          bannerWait_.start(kBannerWaitMs, [this] { bannerShow(); });
        }
        break;
      case BannerPhase::waiting:
      case BannerPhase::shown:
        // Rule swaps render directly.
        banner_.setSpec(*active);
        describeBanner(*active);
        break;
    }
    return;
  }
  if (bannerPhase_ == BannerPhase::hidden) return;
  bannerWait_.cancel();
  bannerPhase_ = BannerPhase::hidden;
  banner_.setVisible(false);
  updateChromeHeight();
}

void PluginRoot::describeBanner(const BannerSpec& spec) {
  const auto text = plainText(spec.content);
  banner_.setDescription(text);
  // Its buttons keep their visible labels as names ("Open Settings",
  // "Ignore") and carry the alert as context.
  for (auto* child : banner_.getChildren())
    if (auto* button = dynamic_cast<juce::Button*>(child)) button->setDescription(text);
}

bool PluginRoot::viewportFits() const {
  // The viewport is the parent the shell scales us into; it fits once it is
  // at least the banner-inclusive box at the current scale (2px tolerance
  // for rounding). No parent yet: the check reruns when one arrives.
  const auto* parent = getParentComponent();
  if (parent == nullptr) return false;
  const float scale = getTransform().mat00;  // pure uniform scale from the shell
  return parent->getHeight() >= designHeight() * scale - 2;
}

void PluginRoot::componentMovedOrResized(juce::Component&, bool, bool) {
  if (bannerPhase_ == BannerPhase::waiting && viewportFits()) bannerShow();
}

void PluginRoot::parentHierarchyChanged() {
  if (auto* top = getTopLevelComponent(); top != this && top != keyWindow_.getComponent()) {
    if (keyWindow_ != nullptr) keyWindow_->removeKeyListener(&focusPolicy_);
    keyWindow_ = top;
    top->addKeyListener(&focusPolicy_);
  }
  auto* parent = getParentComponent();
  if (parent == watchedParent_) return;
  if (watchedParent_ != nullptr) watchedParent_->removeComponentListener(this);
  watchedParent_ = parent;
  if (watchedParent_ != nullptr) watchedParent_->addComponentListener(this);
  componentMovedOrResized(*this, false, true);
}

// Keyboard focus (see the header): JUCE's tab order, with no default.
std::unique_ptr<juce::ComponentTraverser> PluginRoot::createKeyboardFocusTraverser() {
  return std::make_unique<NoDefaultFocus>();
}

bool PluginRoot::FocusPolicy::keyPressed(const juce::KeyPress& key, juce::Component*) {
  if (root_.previewDialogKey(key)) return true;
  // Focus resting on the window itself (a standalone DocumentWindow takes
  // it when the OS activates it) is nothing focused as far as the UI goes.
  auto* focused = juce::Component::getCurrentlyFocusedComponent();
  const bool windowKey = focused == nullptr || focused == root_.keyWindow_.getComponent();
  if (focused != nullptr && !root_.isParentOf(focused)) focused = nullptr;

  // A dialog is the whole UI while it is up: Tab and Escape are its own
  // even before it has the focus, and a key that would act on a control
  // behind it moves the focus to it instead. Other keys it leaves alone,
  // so Space and Enter still reach the host.
  if (auto* modal = root_.frontModal()) {
    if (key == juce::KeyPress::escapeKey || key.isKeyCode(juce::KeyPress::tabKey)) return modal->keyPressed(key);
    if (focused == nullptr || focused == modal || modal->isParentOf(focused)) return false;
    modal->takeFocus();
    return true;
  }
  // Shift+F10 (and the Applications key): the context menu or Advanced
  // panel of the focused control, or of the group it sits in.
  if (a11y::isContextMenuKey(key)) {
    for (auto* c = focused; c != nullptr && c != &root_; c = c->getParentComponent())
      if (auto* target = dynamic_cast<a11y::ContextMenuTarget*>(c)) {
        target->keyboardContextMenu();
        return true;
      }
    return false;
  }
  if (focused != nullptr) return false;
  if (windowKey && root_.liveShortcut(key)) return true;
  // A screen opened with the mouse leaves nothing focused, so its Escape
  // arrives here rather than through PluginRoot::keyPressed.
  if (key == juce::KeyPress::escapeKey) return root_.closeFrontScreen();
  if (key.isKeyCode(juce::KeyPress::tabKey)) {
    // The Settings takeover is its own Tab cycle while it is up: its content
    // is out of the root's order, and the chrome under it must stay out of
    // reach.
    auto* settings = root_.settingsInFront();
    const auto order = juce::KeyboardFocusTraverser().getAllComponents(
        settings != nullptr ? static_cast<juce::Component*>(settings) : &root_);
    if (order.empty()) return false;
    (key.getModifiers().isShiftDown() ? order.back() : order.front())->grabKeyboardFocus();
    return true;
  }
  // The scroll keys move the screen's main scroller, as a browser scrolls
  // its document with nothing focused. (With a control focused they bubble
  // up from it to the scroller around it instead, DragScroller::keyPressed,
  // so this is the only route they need here.)
  auto* scroller = root_.frontScroller();
  return scroller != nullptr && scroller->scrollByKey(key);
}

bool PluginRoot::FocusPolicy::keyStateChanged(bool isKeyDown, juce::Component*) {
  if (!isKeyDown && root_.live_) root_.live_->releaseStepKeys();
#if JUCE_WINDOWS
  // JUCE reports VK_APPS through key-state callbacks rather than keyPressed.
  const bool down = juce::KeyPress::isKeyCurrentlyDown(a11y::kApplicationsKey);
  if (down && !std::exchange(applicationsKeyDown_, down)) return keyPressed(juce::KeyPress(a11y::kApplicationsKey), nullptr);
  applicationsKeyDown_ = down;
#endif
  return false;
}

SettingsScreen* PluginRoot::settingsInFront() const {
  // A modal over the page takes the keyboard with it.
  if (frontModal() != nullptr) return nullptr;
  return settings_.get();
}

DragScroller* PluginRoot::frontScroller() {
  if (frontModal() != nullptr) return nullptr;  // behind a scrim: nothing moves
  if (settings_ != nullptr) return &settings_->scroller();
  if (live_ || tunerShown() || signInShown()) return nullptr;
  if (browserShown()) return &browser_->scroller();
  return &main_.chainScreen().scroller();
}

void PluginRoot::FocusPolicy::mouseDown(const juce::MouseEvent& event) {
  // A text field may already have taken focus in its own mouseDown.
  auto* focused = juce::Component::getCurrentlyFocusedComponent();
  auto* pressed = event.eventComponent;
  if (focused == nullptr || pressed == nullptr || !root_.isParentOf(focused)) return;
  if (focused == pressed || focused->isParentOf(pressed) || pressed->isParentOf(focused)) return;
  focused->giveAwayKeyboardFocus();
}

// A text field, a menu or deck, or a dialog has the keyboard: a key that
// bubbles out of it is still not the screen's to act on.
bool PluginRoot::keysBelongElsewhere(const juce::Component& focused) const {
  if (frontModal() != nullptr || overlay_.isParentOf(&focused)) return true;
  for (auto* c = &focused; c != nullptr && c != this; c = c->getParentComponent())
    if (dynamic_cast<const juce::TextEditor*>(c) != nullptr) return true;
  return false;
}

bool PluginRoot::liveShortcut(const juce::KeyPress& key) {
  if (!live_ || settings_ || !live_->isShowing() || isCurrentlyBlockedByAnotherModalComponent() ||
      getPeer() == nullptr || !getPeer()->isFocused()) return false;
  for (auto* child : overlay_.getChildren())
    if (child->isVisible() && dynamic_cast<Popover*>(child) != nullptr) return false;
  return live_->handleShortcut(key);
}

bool PluginRoot::moveToGroup(bool forward) {
  auto* settings = settingsInFront();
  auto* group = a11y::moveToGroup(settings != nullptr ? static_cast<juce::Component&>(*settings) : *this, forward);
  if (group == nullptr) return false;
#if JUCE_MAC
  // NVDA and Narrator name a group as focus enters it; VoiceOver reads only
  // the control, so say where it landed.
  help::announce(group->getTitle() + " group");
#endif
  return true;
}

// Keys bubble up to here from a focused control, so this is the keyboard
// user's path only: with nothing focused (any mouse or touch use) every key
// goes to FocusPolicy and, unclaimed there, on to the host.
bool PluginRoot::keyPressed(const juce::KeyPress& key) {
  auto* focused = getCurrentlyFocusedComponent();
  if (focused == nullptr || !isParentOf(focused)) return false;
  const bool screenKeys = !keysBelongElsewhere(*focused);
  if (screenKeys && live_ && live_->isParentOf(focused) && liveShortcut(key)) return true;
  bool forward = true;
  if (a11y::isGroupKey(key, forward)) return screenKeys && moveToGroup(forward);
  if (key != juce::KeyPress::escapeKey) return false;
  // Escape is the screen's Back; with no screen open, or from a field, menu
  // or dialog that let it through, it drops the focus.
  if (screenKeys && closeFrontScreen()) return true;
  focused->giveAwayKeyboardFocus();
  return true;
}

bool PluginRoot::closeFrontScreen() {
  if (settings_ != nullptr) {
    closeSettings();  // returns focus to settingsOpener_
    return true;
  }
  if (tunerShown()) {
    setTunerShown(false);  // returns focus to the tuner button
    return true;
  }
  if (live_) {
    if (!live_->finishEditing()) closeLive();
    return true;
  }
  if (signInShown()) {
    signIn_->back();  // the page's back arrow; authFlowChanged returns focus to signInOpener_
    return true;
  }
  if (browserShown()) {
    // The browser's Close, posted: it tears down the browser the focused
    // control sits in. setBrowserShown returns focus to browserOpener_.
    juce::MessageManager::callAsync([self = juce::Component::SafePointer<PluginRoot>(this)] {
      if (self != nullptr && self->browser_ != nullptr && self->browser_->onClose) self->browser_->onClose();
    });
    return true;
  }
  // An open block card: its back arrow, focus returning to the block's tile.
  return main_.isVisible() && main_.chainScreen().back();
}

void PluginRoot::bannerShow() {
  bannerWait_.cancel();
  bannerPhase_ = BannerPhase::shown;
  banner_.setVisible(!live_);
  resized();
  if (live_) return;
  if (const auto& spec = services_.banners.active()) help::announce(plainText(spec->content));
}

void PluginRoot::handleBannerAction(BannerAction action) {
  switch (action) {
    case BannerAction::openSettings:
      openSettings(SettingsScreen::Tab::system);
      break;
    case BannerAction::switchToAsio:
      services_.audioDevice.setDeviceType("ASIO");
      break;
    case BannerAction::openMicSettings:
      services_.audioDevice.openMicSettings();
      break;
  }
}

// Takeovers
void PluginRoot::setTunerShown(bool shown) {
  if (shown == tunerShown()) return;
  // A MIDI toggle can arrive while the DAW owns focus. Move focus only
  // within an active editor, and on close only if the tuner held it.
  const bool moveFocus = frontModal() == nullptr && getPeer() != nullptr && getPeer()->isFocused()
      && (shown ? hasKeyboardFocus(true) : tuner_->hasKeyboardFocus(true));
  if (shown) {
    if (live_) live_->finishEditing();
    tuner_ = std::make_unique<TunerView>(services_);
    tuner_->onClose = [this] { setTunerShown(false); };
    addAndMakeVisible(*tuner_);
    overlay_.toFront(false);  // popovers and the toast stay above the takeover
  } else {
    tuner_.reset();
  }
  syncTakeovers();
  header_.setTunerShown(shown);
  resized();
  if (!moveFocus) return;
  if (shown) tuner_->grabKeyboardFocus();
  else if (live_) live_->focusTuner();
  else header_.focusTunerButton();
}

// The MIDI-mapped tuner control.
void PluginRoot::tunerToggleRequested() {
  // Settings covers the whole window: close it so the tuner shows.
  if (!tunerShown()) closeSettings();
  setTunerShown(!tunerShown());
}

void PluginRoot::setBrowserShown(bool shown) {
  if (shown == browserShown()) return;
  // The keyboard follows the screen only when it is already in the plugin.
  const bool transferFocus = hasKeyboardFocus(true);
  if (shown) {
    browserOpener_.remember(*this);
    browser_ = std::make_unique<ToneBrowser>(services_);
    // Closing without picking abandons any pending swap / insert target.
    browser_->onClose = [this] {
      services_.loadFlow.clearPendingTargets();
      setBrowserShown(false);
    };
    // The browser's sign-in CTAs run the login flow and return to this
    // same browser.
    browser_->onSignIn = [this] {
      if (signInShown()) return;
      services_.connection.requireConnection([this] { services_.session.login(ToneSession::LoginIntent::browse); });
    };
    browser_->onSearchByAudio = [this] {
      services_.connection.requireConnection([this] { openAudioSearch(); });
    };
    // Right above the faceplate: under a tuner, Settings and the overlay.
    addChildComponent(*browser_, getIndexOfChildComponent(&faceplate_) + 1);
  } else {
    closeAudioSearch();
    browser_.reset();
  }
  syncTakeovers();
  resized();
  if (!transferFocus) {
    if (!shown) browserOpener_.forget();
    return;
  }
  juce::MessageManager::callAsync([self = juce::Component::SafePointer(this), shown] {
    if (self == nullptr || self->browserShown() != shown || self->hasKeyboardFocus(true)) return;
    // Into the browser as it opens; on close back to what opened it.
    if (shown) a11y::focusFirst(*self->browser_);
    else self->browserOpener_.restore(&self->main_);
  });
}

// What a takeover covers is hidden, not left painting underneath: the meters
// tick at 30 Hz and would otherwise repaint for nothing.
void PluginRoot::syncTakeovers() {
  const bool tuner = tunerShown(), browser = browserShown(), signIn = signInShown();
  const bool column = browser || signIn;  // something covers the whole column
  if (live_) live_->setVisible(!tuner);
  header_.setVisible(!live_);
  main_.setVisible(!live_ && !tuner && !column);
  faceplate_.setVisible(!live_ && (tuner || !column));
  if (browser_) browser_->setVisible(!live_ && !tuner && !signIn);
  if (signIn_) signIn_->setVisible(!live_ && !tuner);
}

void PluginRoot::closeTunerThen(const std::function<void()>& fn) {
  setTunerShown(false);
  if (fn) fn();
}

void PluginRoot::showChainThen(const std::function<void()>& fn) {
  setTunerShown(false);
  if (browserShown()) {
    services_.loadFlow.clearPendingTargets();
    setBrowserShown(false);
  }
  main_.chainScreen().returnToGallery();
  if (fn) fn();
}

void PluginRoot::logout() {
  services_.loadFlow.clearPendingTargets();
  setBrowserShown(false);
  services_.session.logout();
}

// Layout
void PluginRoot::paint(juce::Graphics& g) { g.fillAll(theme::kBlack); }

void PluginRoot::openLive() {
  if (live_ || settings_ || frontModal()) return;
  showChainThen({});
  const bool focus = liveOpener_.remember(*this);
  live_ = std::make_unique<LiveView>(services_);
  live_->onClose = [this] { closeLive(); };
  live_->onTuner = [this] { setTunerShown(true); };
  addChildComponent(*live_);
  live_->toBehind(&overlay_);
  hintBar_.setVisible(false);
  banner_.setVisible(false);
  services_.hints.setHover({});
  syncTakeovers();
  services_.shell.setLiveFullscreen(true);
  resized();
  if (focus) a11y::focusFirst(*live_);
}

void PluginRoot::closeLive() {
  if (!live_) return;
  live_->stopCues();  // teardown is queued, a clock tick may already be pending
  juce::MessageManager::callAsync([safe = juce::Component::SafePointer<PluginRoot>(this)] {
    if (safe == nullptr || !safe->live_) return;
    safe->setTunerShown(false);
    const bool focus = safe->live_->hasKeyboardFocus(true);
    safe->live_.reset();
    safe->services_.shell.setLiveFullscreen(false);
    safe->hintBar_.setVisible(safe->hintsVisible_);
    safe->banner_.setVisible(safe->bannerPhase_ == BannerPhase::shown);
    safe->syncTakeovers();
    safe->resized();
    if (focus && !safe->liveOpener_.restore()) safe->header_.focusAccount();
    safe->liveOpener_.forget();
    safe->connectionProblemChanged();
    safe->updateNoticeChanged();
  });
}

void PluginRoot::openSettings(SettingsScreen::Tab tab) {
  if (settings_ != nullptr) {
    settings_->setTab(tab);
    return;
  }
  settings_ = std::make_unique<SettingsScreen>(services_, tab);
  settings_->onClose = [this] { closeSettings(); };
  settings_->setBounds(getLocalBounds());
  // Above the content column, below the overlay layer.
  addChildComponent(*settings_);
  settings_->toBehind(&overlay_);
  settings_->setVisible(true);
  services_.hints.setHover({});

  // Focus left behind the screen (the account button its menu hands focus
  // back to) would strand the keyboard: Tab walks only the Settings page,
  // and Escape would act on a control the screen covers. Move it to the
  // page's first control and remember the opener for the way back.
  if (settingsOpener_.remember(*this)) a11y::focusFirst(*settings_);
}

void PluginRoot::closeSettings() {
  if (settings_ == nullptr) return;
  // Deferred: the close click comes from a button inside the screen.
  juce::MessageManager::callAsync([safe = juce::Component::SafePointer<PluginRoot>(this)] {
    if (safe == nullptr || safe->settings_ == nullptr) return;
    const bool focusInside = safe->settings_->hasKeyboardFocus(true);
    safe->settings_.reset();
    // Keyboard focus was on the page: return it to what opened Settings.
    if (focusInside) safe->settingsOpener_.restore();
    safe->settingsOpener_.forget();
  });
}

void PluginRoot::resized() {
  overlay_.setBounds(getLocalBounds());
  if (settings_ != nullptr) settings_->setBounds(getLocalBounds());
  for (auto* modal : {static_cast<ModalLayer*>(audioSearch_.get()), static_cast<ModalLayer*>(updateNotice_.get()),
                      static_cast<ModalLayer*>(connectionModal_.get())})
    if (modal != nullptr) modal->setBounds(getLocalBounds());

  // The banner strip, then the content column at its full height (the core
  // plus the stretch); while the window has the strip's space but the
  // banner isn't shown yet, the gap at the bottom is black on black.
  const int slotH = bannerPhase_ == BannerPhase::shown ? AppBanner::kHeight : 0;
  banner_.setBounds(0, 0, design::kWidth, AppBanner::kHeight);
  const int hintH = hintsVisible_ ? design::kHintHeight : 0;
  const int coreH = design::kHeight + stretch_;
  auto column = juce::Rectangle<int>(0, slotH, design::kWidth, coreH + hintH);
  if (hintsVisible_) hintBar_.setBounds(column.removeFromBottom(hintH));
  header_.setBounds(column.removeFromTop(PluginHeader::kHeight));
  if (browser_) browser_->setBounds(column);  // the rest, faceplate included
  if (signIn_) signIn_->setBounds(column);
  faceplate_.setBounds(column.removeFromBottom(Faceplate::kHeight));
  main_.setBounds(column);
  if (live_) live_->setBounds(getLocalBounds());
  if (tuner_) tuner_->setBounds(live_ ? getLocalBounds() : column);

  // The toast floats above the faceplate, measured from the overlay's bottom;
  // over the tone browser or the sign-in screen (no faceplate) it floats the
  // same gap above the column's foot.
  const int belowColumn = getHeight() - (slotH + coreH + hintH);
  const int plateH = browser_ || signIn_ ? 0 : design::kPlateHeight;
  toast_.setBottomOffset(belowColumn + plateH + hintH + kToastGap);
}

}  // namespace t3k::ui
