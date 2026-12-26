#include "UpdateNotice.h"

#include <cmath>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

namespace {
struct RemindOption {
  int days;
  const char* label;
};
constexpr RemindOption kRemindOptions[] = {{1, "1 day"}, {7, "7 days"}, {30, "30 days"}};

// Bare underlined text button (`background: transparent; border: none;
// text-decoration: underline`).
class LinkButton : public Clickable {
public:
  LinkButton(const juce::String& label, float px, juce::Colour colour = theme::kWhite)
      : Clickable(label), label_(label), font_(Fonts::sans(px)), colour_(colour) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setSize(static_cast<int>(std::ceil(Fonts::width(font_, label_))), Fonts::normalLineHeight(font_));
  }
  void paintButton(juce::Graphics& g, bool over, bool down) override {
    g.setColour(over || down || hasKeyboardFocus(false) ? colour_.brighter() : colour_);
    const float baseline = Fonts::cssBaseline(font_, static_cast<float>(getHeight()));
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText(font_, label_, 0, baseline);
    glyphs.draw(g);
    g.fillRect(juce::Rectangle<float>(0, baseline + font_.getDescent() * 0.35f, Fonts::width(font_, label_), 1.0f));
  }

private:
  juce::String label_;
  juce::Font font_;
  juce::Colour colour_;
};
}  // namespace

class UpdateNotice::Card : public juce::Component, private UpdateCheck::Listener {
public:
  Card(UpdateNotice& owner, const UpdateInfo& info, UpdateCheck* updates)
      : owner_(owner),
        updates_(updates),
        info_(info),
        title_("Update available: v" + info.version),
        message_(kMessagePx, kMessageLineHeight, theme::kMuted, juce::Justification::centred),
        status_(kMessagePx, kMessageLineHeight, theme::kWhite, juce::Justification::centred),
        download_("Download update", PillButton::Style::filled),
        close_(Icon::X, theme::kIconBoxSize, 16) {
    setOpaque(false);
    message_.setText(Html::toRichText(info.messageHtml));
    message_.onLink = [](const juce::String& href) { juce::URL(href).launchInDefaultBrowser(); };
    download_.onClick = [this, url = info.url] {
      if (url.isEmpty()) help::announce("Test dialog: no update will be downloaded.");
      else if (updates_ && updates_->update() == info_) updates_->downloadOrCancel();
      else if (!updates_) juce::URL(url).launchInDefaultBrowser();
    };
    close_.setActive(false);
    close_.setName("Close");
    close_.setTitle("Close");
    close_.setDescription("Reminds you again in 1 day.");
    close_.onClick = [this] { owner_.remind(kDismissDays); };
    for (const auto& option : kRemindOptions) {
      auto button = std::make_unique<LinkButton>(option.label, kRemindPx);
      button->setTitle("Remind me in " + juce::String(option.label));
      button->onClick = [this, days = option.days] { owner_.remind(days); };
      addAndMakeVisible(*button);
      remind_.push_back(std::move(button));
    }
    if (updates_) {
      hide_.setDescription("Hide future update pop-ups. Turn Show Update Notices back on in Plugin Settings.");
      hide_.onClick = [this] {
        updates_->setShowNotices(false);
        help::announce("Update notices off. You can turn them on in Plugin Settings.");
      };
      addAndMakeVisible(hide_);
    }
    addAndMakeVisible(message_);
    addAndMakeVisible(download_);
    if (updates_ && updates_->nativeOffer()) {
      addChildComponent(status_);
      install_.onClick = [this] {
        if (updates_->update() == info_) updates_->install();
      };
      addChildComponent(install_);
      keepPlaying_.onClick = [this] { updates_->continuePlaying(); };
      addAndMakeVisible(keepPlaying_);
    }
    addAndMakeVisible(close_);
    if (updates_) updates_->addListener(this);
    updateStatusChanged();
  }

  ~Card() override {
    if (updates_) updates_->removeListener(this);
  }

  void updateNoticeChanged() override {}  // PluginRoot replaces the modal when the offer changes.
  void updateStatusChanged() override {
    if (updates_ && updates_->nativeOffer() && updates_->update() == info_) {
      // Keep the release notes and their keyboard-focusable links intact.
      const auto status = updates_->status();
      status_.setText({TextRun::plain(status)});
      status_.setVisible(status.isNotEmpty());
      owner_.setDescription((message_.plainText() + " " + status).trim());
      download_.setLabel(updates_->actionLabel());
      download_.setName(updates_->actionLabel());
      const bool ready = updates_->ready();
      if ((ready && download_.hasKeyboardFocus(false)) || (!ready && install_.hasKeyboardFocus(false)))
        keepPlaying_.grabKeyboardFocus();
      download_.setVisible(!ready);
      install_.setVisible(ready);
      if (isShowing() && status.isNotEmpty()) help::announce(status);
    }
    layout();
    resized();
  }

  // Content-driven height: 1px border, 24px padding, 16px gaps.
  void layout() {
    const int contentW = kCardW - 2 * (1 + kCardPad);
    message_.setWidth(juce::jmin(kMessageMaxW, contentW));
    if (status_.isVisible()) status_.setWidth(message_.getWidth());
    const int titleH = Fonts::normalLineHeight(kTitlePx);
    const int remindH = Fonts::normalLineHeight(kRemindPx);
    const int h = 2 * (1 + kCardPad) + titleH + kGap + message_.getHeight() + kGap + download_.getHeight() + kGap +
                  remindH + (status_.isVisible() ? status_.getHeight() + kGap : 0);
    setSize(kCardW, h);
  }

  void resized() override {
    auto column = getLocalBounds().reduced(1 + kCardPad);
    close_.setTopRightPosition(getWidth() - 1 - kCloseInset, 1 + kCloseInset);
    titleBox_ = column.removeFromTop(Fonts::normalLineHeight(kTitlePx));
    column.removeFromTop(kGap);
    message_.setTopLeftPosition(column.getCentreX() - message_.getWidth() / 2, column.getY());
    column.removeFromTop(message_.getHeight() + kGap);
    if (status_.isVisible()) {
      status_.setTopLeftPosition(message_.getX(), column.getY());
      column.removeFromTop(status_.getHeight() + kGap);
    }
    auto& action = install_.isVisible() ? install_ : download_;
    const int extra = keepPlaying_.isVisible() ? keepPlaying_.getWidth() + kGap : 0;
    action.setTopLeftPosition(column.getCentreX() - (action.getWidth() + extra) / 2, column.getY());
    keepPlaying_.setTopLeftPosition(action.getRight() + kGap,
                                   action.getBounds().getCentreY() - keepPlaying_.getHeight() / 2);
    column.removeFromTop(action.getHeight() + kGap);
    // Separate the permanent choice from the three temporary reminders.
    const auto remindFont = Fonts::sans(kRemindPx);
    remindLabelW_ = static_cast<int>(std::ceil(Fonts::width(remindFont, kRemindLabel)));
    int rowW = remindLabelW_;
    for (const auto& b : remind_) rowW += kRemindGap + b->getWidth();
    if (hide_.isVisible()) rowW += 2 * kRemindGap + hide_.getWidth();
    remindRow_ = column.removeFromTop(Fonts::normalLineHeight(kRemindPx)).withSizeKeepingCentre(rowW, Fonts::normalLineHeight(kRemindPx));
    int x = remindRow_.getX() + remindLabelW_;
    for (const auto& b : remind_) {
      x += kRemindGap;
      b->setTopLeftPosition(x, remindRow_.getY());
      x += b->getWidth();
    }
    hide_.setTopLeftPosition(x + 2 * kRemindGap, remindRow_.getY());
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, kCardRadius, theme::kSurface);
    paint::border(g, box, kCardRadius, theme::kBorder);
    const auto titleFont = Fonts::sans(kTitlePx);
    g.setColour(theme::kWhite);
    juce::GlyphArrangement title;
    title.addLineOfText(titleFont, title_, titleBox_.getCentreX() - Fonts::width(titleFont, title_) / 2,
                        titleBox_.getY() + Fonts::cssBaseline(titleFont, static_cast<float>(titleBox_.getHeight())));
    title.draw(g);
    const auto remindFont = Fonts::sans(kRemindPx);
    g.setColour(theme::kMuted);
    juce::GlyphArrangement label;
    label.addLineOfText(remindFont, kRemindLabel, static_cast<float>(remindRow_.getX()),
                        remindRow_.getY() + Fonts::cssBaseline(remindFont, static_cast<float>(remindRow_.getHeight())));
    label.draw(g);
  }

private:
  static constexpr const char* kRemindLabel = "Remind me in";

  UpdateNotice& owner_;
  UpdateCheck* updates_;
  UpdateInfo info_;
  juce::String title_;
  RichTextView message_, status_;
  PillButton download_;
  PillButton install_{"Install and quit", PillButton::Style::filled};
  PillButton keepPlaying_{"Continue playing", PillButton::Style::outline};
  IconButton close_;
  LinkButton hide_{"Don't show again", kRemindPx, theme::kLinkBlue};
  std::vector<std::unique_ptr<LinkButton>> remind_;
  juce::Rectangle<int> titleBox_, remindRow_;
  int remindLabelW_ = 0;
};

UpdateNotice::UpdateNotice(Backdrop backdrop, const UpdateInfo& info, UpdateCheck* updates)
    : ModalLayer(std::move(backdrop)), card_(std::make_unique<Card>(*this, info, updates)) {
  setName("update notice");
  setTitle("Update available: v" + info.version);
  if (getDescription().isEmpty()) setDescription(plainText(Html::toRichText(info.messageHtml)));
  onEscape = [this] { remind(kDismissDays); };
  setContent(*card_);
}

UpdateNotice::~UpdateNotice() = default;

}  // namespace t3k::ui
