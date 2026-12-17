#include "ToneBrowser.h"

#include <algorithm>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/MenuRow.h"
#include "widgets/Popover.h"

namespace t3k::ui {

namespace {
// The preview's copy (Select Tone mockups, signed out): the CTA under the
// trending cards, and the page a card click lands on.
constexpr const char* kTrendingFooterCopy = "Discover a zillion more tones.";
constexpr const char* kSignInHeading = "Sign in to see your tones and discover a zillion new ones.";
constexpr const char* kSignInLabel = "Sign in or create free account";
constexpr const char* kFetchError = "Failed to load tones from TONE3000.";
constexpr const char* kOffline = "Effects work offline. Connect to browse tones.";
constexpr const char* kAudioEmptyCopy = "No close matches. Try a different clip or fewer filters.";
constexpr const char* kAudioFailed = "Search failed.";
constexpr const char* kPickError = "Failed to load that tone. Please try again.";
constexpr float kPickErrorPx = 12;
constexpr float kEmptyPx = 13;
constexpr float kSearchPx = 14;
constexpr int kSearchIcon = 18;
constexpr int kSearchPadX = 16;
constexpr int kSearchIconGap = 10;
// Cards slide under the filter row and the paginator through this much
// black (paint::scrollFades).
constexpr int kScrollFade = 32;

std::unique_ptr<PillButton> makeFilledButton(const juce::String& label) {
  return std::make_unique<PillButton>(label, PillButton::Style::filled);
}
}  // namespace

// Built-ins are actions on the selected slot, independent of the catalog
// page, search filters and sign-in state.
class ToneBrowser::EffectChoices : public PillButton {
public:
  explicit EffectChoices(ToneBrowser& browser) : PillButton("Effects", Style::outline), menu_(browser) {
    setLeadingIcon(Icon::Plus, 14);
    setTitle(getButtonText());
    setComponentID("t3kFx");
    setExplicitFocusOrder(2);  // after Back, before the counter-scaled body
    setHelpText("Effects: Add a built-in effect at this point in the chain. Works offline.");
    onClick = [this] {
      if (menu_.isOpen()) close();
      else menu_.open(*this, Popover::Align::right, 8);
    };
  }
  ~EffectChoices() override { close(); }

  void close() { menu_.close(); }

private:
  // One column per category, in registry order. The menu takes the scale
  // of the header, so its geometry stays fixed even as the browser zooms.
  class Menu : public Popover {
  public:
    explicit Menu(ToneBrowser& browser) {
      int bottom = 0;
      for (const auto effect : allEffects) {
        const auto category = juce::String::fromUTF8(effectCategory(effect));
        if (columns_.empty() || columns_.back()->getTitle() != category) {
          const int x = columns_.empty() ? kInset : columns_.back()->getRight() + kGap;
          auto column = std::make_unique<a11y::AccessibleGroup>(category);
          column->setBounds(x, kInset, kCategoryWidth, kHeading);
          addAndMakeVisible(*column);
          columns_.push_back(std::move(column));
        }
        auto& column = *columns_.back();
        const auto title = juce::String::fromUTF8(effectTitle(effect));
        auto row = std::make_unique<MenuRow>(title, std::nullopt);
        row->setTitle("Add " + title);
        row->setComponentID("add" + title.removeCharacters(" "));
        row->setHelpText(row->getTitle() + ": " + juce::String::fromUTF8(effectHint(effect)));
        row->onClick = [this, &browser, effect] {
          if (!isOpen()) return;
          close();
          browser.pickEffect(effect);
        };
        row->setBounds(0, column.getHeight(), kCategoryWidth, MenuRow::kHeight);
        column.setSize(kCategoryWidth, row->getBottom());
        column.addAndMakeVisible(*row);
        rows_.push_back(std::move(row));
        bottom = std::max(bottom, column.getBottom());
      }
      setSize(columns_.back()->getRight() + kInset, bottom + kInset);
    }

    bool keyPressed(const juce::KeyPress& key) override {
      if (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)
        return a11y::moveToGroup(*this, key == juce::KeyPress::rightKey) != nullptr;
      return Popover::keyPressed(key);
    }

    void paint(juce::Graphics& g) override {
      const auto box = getLocalBounds().toFloat();
      paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
      paint::border(g, box, theme::kPanelCorner, theme::kBorder);
      for (const auto& column : columns_) {
        const auto heading = column->getBounds().withHeight(kHeading).reduced(MenuRow::kDropdown.padX, 0);
        paint::text(g, column->getTitle().toUpperCase(), heading, Fonts::mono(12), theme::kMuted);
        if (column != columns_.front()) {
          g.setColour(theme::kBorder);
          g.fillRect(column->getX() - kGap / 2, kInset, 1, getHeight() - 2 * kInset);
        }
      }
    }

  private:
    static constexpr int kInset = kBorder + 8, kGap = 16, kCategoryWidth = 156, kHeading = 30;
    std::vector<std::unique_ptr<a11y::AccessibleGroup>> columns_;
    std::vector<std::unique_ptr<MenuRow>> rows_;
  };

  Menu menu_;
};

// Everything under the ← row, at 1x whatever the window zoom.
class ToneBrowser::Body : public juce::Component {
public:
  explicit Body(ToneBrowser& owner) : owner_(owner) {}
  void paintOverChildren(juce::Graphics& g) override { owner_.paintScrollFades(g); }

private:
  ToneBrowser& owner_;
};

// The scrolled column: hosts the cards, prompts and paginator, and paints
// the two bare text rows (pick error, empty copy) itself.
class ToneBrowser::Content : public a11y::AccessibleGroup {
public:
  Content() : AccessibleGroup("Results") {}
  juce::String pickError, emptyCopy;
  juce::Rectangle<int> pickErrorBox, emptyBox;

  void paint(juce::Graphics& g) override {
    if (pickError.isNotEmpty()) paint::text(g, pickError, pickErrorBox, Fonts::sans(kPickErrorPx), theme::kBrandRed);
    if (emptyCopy.isNotEmpty())
      paint::text(g, emptyCopy, emptyBox, Fonts::sans(kEmptyPx), theme::kMuted, juce::Justification::centred);
  }
};

ToneBrowser::ToneBrowser(Services& services)
    : services_(services),
      state_(services.browser),
      back_("Select Tone", help::Key::closeToneBrowser),
      signInBack_({}, help::Key::browserBackToTrending),
      body_(std::make_unique<Body>(*this)),
      filters_(services, services.browser),
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::vertical)),
      content_(std::make_unique<Content>()) {
  a11y::makeGroup(*this, "Select Tone");
  setOpaque(true);  // covers the meters, chain and faceplate outright
  back_.onClick = [this] {
    if (onClose) onClose();
  };
  back_.setExplicitFocusOrder(1);  // the taller FX pill starts a few pixels higher
  addAndMakeVisible(back_);
  signInBack_.onClick = [this] { setSignInPageShown(false); };
  addChildComponent(signInBack_);
  addAndMakeVisible(*body_);

  search_.setPlaceholder(juce::String::fromUTF8("Search\xe2\x80\xa6"));
  search_.setFontSize(kSearchPx);
  search_.setCornerRadius(kSearchHeight / 2.0f);
  // The right end holds the × while there is text, the Audio button otherwise.
  search_.setPadding(0, kSearchPadX + kSearchIcon + kSearchIconGap,
                     std::max(kSearchPadX + kSearchIcon + kSearchIconGap,
                              AudioButton::kInset + audioButton_.getWidth() + kSearchIconGap));
  search_.setLeadingIcon(Icon::Search, kSearchIcon, kSearchPadX, theme::kGray);
  search_.setClearButton(kSearchIcon, kSearchPadX);
  search_.setText(state_.query.text);
  search_.onChange = [this](const juce::String&) { syncAudioButton(); };
  search_.onEnter = [this] { submit(); };
  search_.onClear = [this] { submit(); };
  search_.onEscape = [this] {
    search_.setText({});
    submit();
  };
  body_->addChildComponent(search_);

  audioField_.setTrailingInset(AudioButton::kInset + audioButton_.getWidth());
  audioField_.onRemove = [this] { removeAudioSearch(); };
  audioField_.onRetry = [this] { fetch(); };
  body_->addChildComponent(audioField_);
  audioButton_.onClick = [this] {
    if (onSearchByAudio) onSearchByAudio();
  };
  body_->addChildComponent(audioButton_);

  filters_.onChange = [this] { queryChanged(); };
  body_->addChildComponent(filters_);

  scroller_->setViewedComponent(content_.get(), false);
  scroller_->setFocusMargin(kGridGap);  // a focused card clears its neighbours' gap
  body_->addAndMakeVisible(*scroller_);
  content_->addChildComponent(dots_);
  paginator_.onPageChange = [this](int page) { setPage(page); };
  body_->addChildComponent(paginator_);

  services_.session.addListener(this);
  services_.audition.addListener(this);
  services_.prefs.addListener(this);
  services_.zoom.addListener(this);
  syncEffects();
  if (signedOut() && !authPending()) state_.audio.reset();  // it went with the session
  // Back to the page this screen was left on, so long as it is the same
  // kind of page (a signed-in search page, or the signed-out trending feed);
  // a fresh visit, or one across a sign-in / out, fetches.
  if (effects_ && !services_.session.online()) {
    offline_ = true;
    loading_ = false;
    rebuildBody();
  } else if (state_.result && state_.resultIsTrending == signedOut() && !authPending()) {
    loading_ = false;
    rebuildCards();
    rebuildBody();
  } else {
    fetch();
  }
}

ToneBrowser::~ToneBrowser() {
  services_.zoom.removeListener(this);
  services_.prefs.removeListener(this);
  services_.audition.removeListener(this);
  services_.session.removeListener(this);
}

// State
void ToneBrowser::syncEffects() {
  if (services_.loadFlow.hasInsertTarget() && services_.prefs.getBool(UiPrefs::kShowChainEffects, false)) {
    if (!effects_) {
      effects_ = std::make_unique<EffectChoices>(*this);
      addChildComponent(*effects_);
    }
  } else if (effects_) {
    effects_->close();
    if (effects_->hasKeyboardFocus(true)) back_.grabKeyboardFocus();
    effects_.reset();
  }
}

void ToneBrowser::visibilityChanged() {
  // The menu lives on the root overlay, above takeovers such as the tuner.
  if (!isVisible() && effects_) effects_->close();
}

void ToneBrowser::prefChanged(const juce::String& key) {
  if (key != UiPrefs::kShowChainEffects) return;
  syncEffects();
  rebuildBody();
}

void ToneBrowser::sessionChanged() {
  // Signed in from the sign-in page: it is done with; signed out: the
  // preview starts on its cards, and a search by audio goes with the session.
  signInPage_ = false;
  if (signedOut()) state_.audio.reset();
  fetch();
}

void ToneBrowser::authFlowChanged() {
  // Held back during an OAuth return; the fetch goes out once it clears.
  if (!authPending() && loading_ && !state_.result) fetch();
}

void ToneBrowser::submit() {
  state_.query.text = search_.text();
  filters_.refresh();  // the default sort follows the text
  queryChanged();
}

void ToneBrowser::queryChanged() {
  state_.page = 1;
  fetch();
}

void ToneBrowser::setPage(int page) {
  if (page == state_.page) return;
  state_.page = page;
  fetch();
}

void ToneBrowser::fetch() {
  // Pre-mounted during an OAuth return: the token exchange hasn't finished,
  // so we don't yet know whether to render the gate or fetch. Keep the
  // loading state; authFlowChanged reruns this once it clears.
  if (authPending()) return;
  if (offline_) {
    if (!services_.session.online()) {
      services_.toast.show("Still offline. Connect to browse tones.");
      return;
    }
    offline_ = false;
    filters_.refresh();
  }

  // Signed out: the trending preview (a search would only fail with
  // not_authenticated and trip the client's re-auth callback).
  if (signedOut()) {
    fetchTrending();
    return;
  }
  if (byAudio()) {
    fetchSimilar();
    return;
  }

  fetchScope_.reset();  // a newer request supersedes anything in flight
  loading_ = true;
  error_ = false;
  rebuildBody();
  services_.session.searchTones(state_.query, state_.page, kPageSize, fetchScope_.wrap([this](ui::Result<TonePage> r) {
    if (r) {
      state_.resultIsTrending = false;
      pageLoaded(std::move(*r.value));
    } else {
      pageFailed();
    }
  }));
}

// The trending feed is one unpaginated page (the API's top 10 for the
// gear), so it lands as a TonePage and the grid needs to know nothing.
void ToneBrowser::fetchTrending() {
  fetchScope_.reset();
  loading_ = true;
  error_ = false;
  rebuildBody();
  services_.session.listTrending(state_.query.gear, fetchScope_.wrap([this](ui::Result<std::vector<Tone>> r) {
    if (!r) return pageFailed();
    TonePage page;
    page.data = std::move(*r.value);
    state_.resultIsTrending = true;
    pageLoaded(std::move(page));
  }));
}

// The nearest tones are one screen: they land as a single page. A failure
// keeps the cards that were showing; the chip in the search box reports it.
void ToneBrowser::fetchSimilar() {
  fetchScope_.reset();
  loading_ = true;
  error_ = false;
  state_.audio->failed = false;
  rebuildBody();
  services_.session.similarTones(state_.audio->embedding, state_.query,
                                 fetchScope_.wrap([this](ui::Result<std::vector<Tone>> r) {
    if (!state_.audio) return;
    if (!r) {
      state_.audio->failed = true;
      loading_ = false;
      rebuildBody();
      help::announce(kAudioFailed);
      return;
    }
    TonePage page;
    page.data = std::move(*r.value);
    state_.resultIsTrending = false;
    pageLoaded(std::move(page));
  }));
}

void ToneBrowser::startAudioSearch(AudioSearch search) {
  if (signedOut()) return;
  // A search by audio starts clean: the text, the sort and every filter go.
  state_.query = ToneQuery{};
  state_.audio = std::move(search);
  search_.setText({});
  filters_.refresh();
  queryChanged();
}

void ToneBrowser::removeAudioSearch() {
  if (!state_.audio) return;
  state_.audio.reset();
  queryChanged();
}

// The box holds text or a clip, never both: typed text swaps the button for
// the field's ×.
void ToneBrowser::syncAudioButton() {
  const bool show = !offline_ && !preview() && !signInPage_ && (byAudio() || search_.text().isEmpty());
  if (show != audioButton_.isVisible()) audioButton_.setVisible(show);
}

void ToneBrowser::pageLoaded(TonePage page) {
  state_.result = std::move(page);
  loading_ = false;
  rebuildCards();
  rebuildBody();
  // Jump to the top whenever fresh results land (page turn / filter).
  scroller_->setViewPosition(0, 0);
  const auto& result = *state_.result;
  if (result.data.empty()) help::announce(emptyCopy());
  else if (state_.resultIsTrending) help::announce(juce::String(result.data.size()) + " trending tones");
  else
    help::announce(juce::String(result.data.size()) + " tones, page " + juce::String(result.page) + " of " +
                   juce::String(result.totalPages));
}

void ToneBrowser::pageFailed() {
  error_ = true;
  loading_ = false;
  rebuildBody();
  help::announce(kFetchError);
}

void ToneBrowser::syncAudition(ToneCard& card) {
  const int id = card.tone().id;
  card.setAudition(services_.audition.status(id), services_.audition.blockId(id));
}

// The play buttons, the glow and the error line follow the audition.
void ToneBrowser::auditionChanged() {
  for (auto& card : cards_) syncAudition(*card);
  if (content_->pickError == errorLine()) return;
  content_->pickError = errorLine();
  layoutContent();
}

void ToneBrowser::pick(const Tone& tone) {
  if (pickingId_) return;
  // The tone auditioning lands as it plays, nothing to resolve. Deferred:
  // landing closes the browser, and this is still inside the card's click.
  if (services_.audition.status(tone.id) != ToneAudition::Status::off) {
    juce::MessageManager::callAsync(scope_.wrap([this, tone] {
      if (pickingId_) return;
      if (!services_.loadFlow.pickAuditioned(tone)) select(tone);
    }));
    return;
  }
  select(tone);
}

void ToneBrowser::pickEffect(ChainEffect effect) {
  // Like keeping an audition, a successful pick destroys this browser.
  juce::MessageManager::callAsync(scope_.wrap([this, effect] {
    if (!effects_ || pickingId_) return;
    if (!services_.loadFlow.pickEffect(effect))
      services_.toast.show("Could not add the effect. Choose an empty slot and try again.");
  }));
}

void ToneBrowser::select(const Tone& tone) {
  pickError_.clear();
  pickingId_ = tone.id;
  rebuildBody();
  // A landed pick closes the browser. If the lookup succeeded but no
  // compatible model remained, the load flow announced it and stayed here.
  services_.session.selectTone(tone.id, scope_, [this](const juce::String& error) {
    pickError_ = error.isEmpty() ? "This tone has no compatible models. Try another." : kPickError;
    pickingId_.reset();
    rebuildBody();
    if (error.isNotEmpty()) help::announce(pickError_);
  });
}

void ToneBrowser::setSignInPageShown(bool shown) {
  if (shown == signInPage_) return;
  signInPage_ = shown;
  rebuildBody();
  scroller_->setViewPosition(0, 0);
  if (shown) help::announce(kSignInHeading);
}

const char* ToneBrowser::emptyCopy() const {
  if (state_.resultIsTrending) return "No trending tones of this type right now. Try another.";
  if (byAudio()) return kAudioEmptyCopy;
  if (state_.query.text.isNotEmpty()) return "No tones match. Try a different search or fewer filters.";
  switch (state_.query.profile) {
    case Profile::none: return "No tones match. Try fewer filters.";
    case Profile::downloaded: return "Tones you download on TONE3000 will show up here.";
    case Profile::favorited: return "Tones you favorite on TONE3000 will show up here.";
    case Profile::created: return "Tones you upload to TONE3000 will show up here.";
  }
  return "";
}

// Children
void ToneBrowser::rebuildCards() {
  cards_.clear();
  if (!state_.result) return;
  for (const auto& tone : state_.result->data) {
    auto card = std::make_unique<ToneCard>(services_.images, services_.meters, tone);
    card->onClick = [this, id = tone.id] {
      // Loading a tone needs the session: signed out, a card is the way to
      // the sign-in page.
      if (preview()) {
        setSignInPageShown(true);
        return;
      }
      const auto it = std::find_if(cards_.begin(), cards_.end(), [id](const auto& c) { return c->tone().id == id; });
      if (it != cards_.end() && (*it)->canSelect()) pick((*it)->tone());
    };
    card->onPlay = [this, tone] {
      // Like a pick, an audition needs the session.
      if (preview()) setSignInPageShown(true);
      else services_.loadFlow.toggleAudition(tone);
    };
    syncAudition(*card);
    content_->addAndMakeVisible(*card);
    cards_.push_back(std::move(card));
  }
}

void ToneBrowser::rebuildBody() {
  const bool previewing = preview();
  if (!previewing) signInPage_ = false;  // the page belongs to the preview
  const bool signInPage = signInPage_;
  const bool showError = offline_ || (error_ && !loading_);
  // A visit that began offline has no mounted cards, even if an earlier
  // visit left a cached result. Show the loading dots while reconnecting.
  const bool hasCards = !cards_.empty();

  // The header row: ← SELECT TONE closes the browser; the sign-in page has
  // the bare ← back to the cards instead.
  back_.setVisible(!signInPage);
  signInBack_.setVisible(signInPage);
  if (effects_) {
    if (signInPage || pickingId_) effects_->close();
    effects_->setVisible(!signInPage);
    effects_->setEnabled(!pickingId_);
  }

  // The search box exists only for a session; signed out the filter row is
  // the gear chips alone (the trending feed's one filter). A profile
  // filter's stream searches titles alone.
  const bool audio = byAudio();
  search_.setVisible(!offline_ && !previewing && !audio);
  audioField_.setVisible(!offline_ && !previewing && audio);
  if (audio)
    audioField_.setClip(state_.audio->clipName,
                        state_.audio->failed ? AudioSearchField::State::failed : AudioSearchField::State::ready);
  syncAudioButton();
  filters_.setGearOnly(previewing);
  filters_.setAudioMode(audio);
  filters_.setVisible(!offline_ && !signInPage);
  search_.setHelpText(help::text(filters_.profileLocked() ? help::Key::browserSearchProfile : help::Key::browserSearch));

  // Body prompt: the sign-in page, or the fetch error with Try again.
  bodyPrompt_.reset();
  if (signInPage) {
    bodyPrompt_ = std::make_unique<BrowserPrompt>(true, kSignInHeading, kCopyMaxWidth, makeFilledButton(kSignInLabel));
    bodyPrompt_->button().onClick = [this] {
      if (onSignIn) onSignIn();
    };
  } else if (showError) {
    const auto* copy = offline_ ? (effects_ ? kOffline : "Connect to browse tones.") : kFetchError;
    bodyPrompt_ = std::make_unique<BrowserPrompt>(false, copy, kErrorMaxWidth, makeFilledButton("Try again"));
    bodyPrompt_->button().onClick = [this] { fetch(); };
  }
  if (bodyPrompt_) content_->addAndMakeVisible(*bodyPrompt_);

  // The preview's CTA closes the list once the feed has answered (it stays
  // put under the dimmed cards while another gear loads).
  footerPrompt_.reset();
  if (previewing && !signInPage && !showError && (hasCards || !loading_)) {
    footerPrompt_ =
        std::make_unique<BrowserPrompt>(true, kTrendingFooterCopy, kCopyMaxWidth, makeFilledButton(kSignInLabel));
    footerPrompt_->button().onClick = [this] {
      if (onSignIn) onSignIn();
    };
    content_->addAndMakeVisible(*footerPrompt_);
  }

  // First load (nothing to dim yet): dots alone. Nothing found: the copy.
  dots_.setVisible(!signInPage && !showError && !hasCards && loading_);
  // A failed search by audio with nothing on screen is not "no matches": the
  // chip already says what happened.
  const bool audioFailed = audio && state_.audio->failed;
  content_->emptyCopy =
      !signInPage && !showError && !hasCards && !loading_ && !audioFailed ? emptyCopy() : juce::String();

  // Cards stay mounted while a new page loads, dimmed and inert under the
  // busy overlay. Other cards dim while one pick resolves.
  const bool cardsVisible = !signInPage && !showError && hasCards;
  for (auto& card : cards_) {
    card->setVisible(cardsVisible);
    const bool picking = pickingId_ && *pickingId_ == card->tone().id;
    card->setLoading(picking);
    card->setDisabled(ToneCard::unavailable(card->tone()) || pickingId_.has_value() || loading_);
  }
  if (cardsVisible && loading_) {
    if (!gridBusy_) {
      gridBusy_ = std::make_unique<BusyOverlay>(BusyOverlay::Align::top);
      content_->addAndMakeVisible(*gridBusy_);
    }
  } else {
    gridBusy_.reset();
  }

  const bool paginate = !signInPage && !showError && state_.result && state_.result->totalPages > 1;
  paginator_.setVisible(paginate);
  if (paginate) {
    paginator_.set(state_.page, state_.result->totalPages);
    paginator_.setAlpha(loading_ ? theme::kDisabledOpacity : 1.0f);
    paginator_.setInterceptsMouseClicks(!loading_, false);
  }

  content_->pickError = errorLine();
  resized();
}

// Layout
void ToneBrowser::paint(juce::Graphics& g) { g.fillAll(theme::kBlack); }

void ToneBrowser::resized() {
  // Design space: the ← row, and the box the body fills under it.
  const int w = getWidth();
  const int colW = std::min(kColumnWidth, w);
  back_.setTopLeftPosition((w - colW) / 2, kPadTop);
  signInBack_.setTopLeftPosition((w - colW) / 2, kPadTop);
  if (effects_)
    effects_->setTopLeftPosition(back_.getX() + colW - effects_->getWidth(),
                                kPadTop + (BackLink::kHeight - effects_->getHeight()) / 2);
  const int top = kPadTop + BackLink::kHeight;
  const int h = std::max(0, getHeight() - top);

  // The body holds 1x on screen: counter-scaled by the zoom and sized in
  // screen pixels over that box.
  const float z = zoom();
  body_->setTransform(juce::AffineTransform::scale(1 / z).translated(0, static_cast<float>(top)));
  body_->setBounds(0, 0, juce::roundToInt(w * z), juce::roundToInt(h * z));
  layoutBody();
}

// Screen pixels from here down. The column under the ← row is kColumnWidth
// design px wide: that times the zoom.
void ToneBrowser::layoutBody() {
  const int w = body_->getWidth(), h = body_->getHeight();
  const int colW = std::min(juce::roundToInt(kColumnWidth * zoom()), w);
  const int colX = (w - colW) / 2;
  int y = 0;
  if (search_.isVisible() || audioField_.isVisible()) {
    y += kHeaderGap;
    search_.setBounds(colX, y, colW, kSearchHeight);
    audioField_.setBounds(colX, y, colW, kSearchHeight);
    audioButton_.setTopLeftPosition(colX + colW - AudioButton::kInset - audioButton_.getWidth(),
                                    y + (kSearchHeight - AudioButton::kHeight) / 2);
    y += kSearchHeight;
  }
  if (filters_.isVisible()) {
    y += kHeaderGap;
    filters_.setColumn({colX, y, colW, FilterBar::kHeight});
    y += FilterBar::kHeight;
  }
  // The paginator is pinned at the bottom, right-aligned to the column; the
  // results scroll between it and the filter row.
  int bottom = h;
  if (paginator_.isVisible()) {
    bottom = h - kPadBottom - Paginator::kHeight;
    paginator_.setTopLeftPosition(colX + colW - paginator_.getWidth(), bottom);
  }
  scroller_->setBounds(0, y, w, std::max(0, bottom - y));
  layoutContent();
}

// Scrolled cards fade out under the filter row and the paginator instead
// of clipping at them; each band shows only while there is more that way.
void ToneBrowser::paintScrollFades(juce::Graphics& g) {
  const int viewY = scroller_->getViewPositionY();
  paint::scrollFades(g, scroller_->getBounds().toFloat(), kScrollFade, viewY > 0,
                     viewY + scroller_->getViewHeight() < content_->getHeight(), juce::Colours::black);
}

void ToneBrowser::layoutContent() {
  const int w = scroller_->getWidth();
  if (w <= 0) return;
  const int colW = std::min(juce::roundToInt(kColumnWidth * zoom()), w);
  const int colX = (w - colW) / 2;
  int y = 0;

  if (errorLine().isNotEmpty()) {
    y += kPickErrorGap;
    const int line = Fonts::normalLineHeight(kPickErrorPx);
    content_->pickErrorBox = {colX, y, colW, line};
    y += line;
  }

  // Tone grid / empty state / prompt.
  y += kContentPadTop;
  if (bodyPrompt_) {
    // The sign-in page's prompt sits in the middle of the body (the
    // mockup centres it); the error prompt tops the column as the cards do.
    const int promptH = bodyPrompt_->heightFor(colW);
    if (signInPage_) y = std::max(y, (scroller_->getHeight() - promptH) / 2);
    bodyPrompt_->setBounds(colX, y, colW, promptH);
    y += bodyPrompt_->getHeight();
  } else if (dots_.isVisible()) {
    dots_.setTopLeftPosition(colX + (colW - dots_.getWidth()) / 2, y + kDotsPadY);
    y += kDotsPadY + dots_.getHeight() + kDotsPadY;
  } else if (content_->emptyCopy.isNotEmpty()) {
    const int line = Fonts::normalLineHeight(kEmptyPx);
    content_->emptyBox = {colX + kEmptyPadX, y + kEmptyPadY, colW - 2 * kEmptyPadX, line};
    y += kEmptyPadY + line + kEmptyPadY;
  } else if (!cards_.empty() && cards_.front()->isVisible()) {
    // Two columns of cards that widen with the window, three once three fit
    // at kMinCardWidth. Grid rows are as tall as their tallest card,
    // fractionally (a wrapped 14px title is 36.4px): the rows accumulate at
    // that precision and each card's edges snap where they land, as the CSS
    // grid does.
    const int gridTop = y;
    const size_t cols = colW >= 3 * kMinCardWidth + 2 * kGridGap ? 3 : 2;
    const int cardW = (colW - static_cast<int>(cols - 1) * kGridGap) / static_cast<int>(cols);
    float rowY = static_cast<float>(y);
    for (size_t i = 0; i < cards_.size(); i += cols) {
      const size_t end = std::min(i + cols, cards_.size());
      float rowH = 0;
      for (size_t j = i; j < end; ++j) rowH = std::max(rowH, cards_[j]->contentHeightFor(cardW));
      const int top = juce::roundToInt(rowY), bottom = juce::roundToInt(rowY + rowH);
      for (size_t j = i; j < end; ++j) {
        cards_[j]->setContentHeight(rowH);
        cards_[j]->setBounds(colX + static_cast<int>(j - i) * (cardW + kGridGap), top, cardW, bottom - top);
      }
      rowY += rowH + kGridGap;
    }
    y = juce::roundToInt(rowY - kGridGap);
    if (gridBusy_) gridBusy_->setBounds(colX, gridTop, colW, y - gridTop);
  }

  // The preview's CTA under the list (its own padding parts it from the
  // last row).
  if (footerPrompt_) {
    footerPrompt_->setBounds(colX, y, colW, footerPrompt_->heightFor(colW));
    y += footerPrompt_->getHeight();
  }

  y += kContentPadBottom;
  content_->setSize(w, std::max(y, scroller_->getHeight()));
  content_->repaint();
}

}  // namespace t3k::ui
