#include "AudioSearchModal.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/TextFlow.h"
#include "core/Theme.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

namespace {
constexpr const char* kTitle = "Search by Audio";
constexpr const char* kSearchLabel = "Search";
constexpr const char* kSearchingLabel = "Searching";
const char* const kDescription =
    "Upload a recording of a tone you like and we\xe2\x80\x99ll find the captures that sound closest to it. ";
constexpr const char* kLearnMoreUrl = "https://www.tone3000.com/blog/search-by-audio-tone2vec";
constexpr const char* kDropCopy = "Drag and drop or click to browse";
constexpr const char* kUploadError = "Upload failed. Try again.";
constexpr const char* kSearchError = "Search failed. Try again.";
constexpr const char* kConfirm = "Replaces your rig with a mono chain. Undo is available.";
constexpr const char* kFocusHint = "Focus is estimated locally. Changing it uploads a new clip.";
constexpr const char* kBestHint = "Review the top pedal and amp/cab chain before applying.";
constexpr const char* kCompareHint = "Choose from up to three pedal and amp/cab chains.";

// The formats the copy promises are the ones this build decodes.
juce::String limitsCopy() {
  return juce::String::fromUTF8(AudioClip::readsMp3() ? "WAV or MP3, 2\xe2\x80\x93" "30 sec" : "WAV, 2\xe2\x80\x93" "30 sec");
}
juce::String fileErrorCopy() {
  return juce::String::fromUTF8(AudioClip::readsMp3() ? "Use a 2\xe2\x80\x93" "30 sec WAV or MP3."
                                                      : "Use a 2\xe2\x80\x93" "30 sec WAV.");
}

// The card (design px).
constexpr int kCardPad = 25, kCorner = 16;
constexpr int kCloseBox = 20, kCloseGlyph = 16, kCloseInset = 11;
constexpr int kTitleTop = 4, kTitleLine = 16, kTitleIcon = 18, kTitleGap = 8;
constexpr float kTitlePx = 14, kBodyPx = 14, kSmallPx = 12, kTimePx = 11;
constexpr int kBodyLine = 18, kSmallLine = 16;
constexpr int kDescriptionTop = 8;
constexpr int kZoneHeight = 120, kZoneCorner = 8, kZonePad = 14;
constexpr int kZoneIcon = 22;
constexpr int kBarMaxWidth = 280, kBarHeight = 3, kBarTop = 12;
constexpr int kClipMaxWidth = 300, kClipPadX = 12, kClipPadY = 8, kClipGap = 12, kWaveHeight = 36;
constexpr int kStatusTop = 8, kStatusIcon = 14, kStatusGap = 6;
constexpr int kButtonTop = 20;
constexpr int kInner = AudioSearchModal::kWidth - 2 * kCardPad;
constexpr int kOptionHeight = 26, kOptionGap = 6;
constexpr int kRigHeight = 76;

const juce::Colour kZoneFill{0xff1c1c1e};
const juce::Colour kZoneBorder = juce::Colour(235, 235, 245).withAlpha(0.30f);
const juce::Colour kZoneOver{0xff00e676};
const juce::Colour kProblem{0xffef4444};
const juce::Colour kDone{0xff00d13b};
const juce::Colour kRaised{0xff2c2c2e};
const juce::Colour kWaveBar{0xff8d8d93};

SegmentedText::Style optionStyle(int width) {
  auto style = SegmentedText::selection();
  style.onBg = theme::kWhite;
  style.onFg = theme::kBlack;
  style.minCellWidth = width;
  return style;
}

class RigOption : public Clickable {
public:
  RigOption() {
    setToggleable(true);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void showChoice(const SearchRig::Choice& choice, bool selected) {
    setTitle(choice.title);
    setHelpText(choice.description);
    setToggleState(selected, juce::dontSendNotification);
    repaint();
  }

  void paintButton(juce::Graphics& g, bool highlighted, bool) override {
    const auto box = getLocalBounds();
    const bool selected = getToggleState();
    paint::fill(g, box.toFloat(), kZoneCorner, selected || highlighted ? kRaised : kZoneFill);
    paint::border(g, box.toFloat(), kZoneCorner, selected ? theme::kWhite : theme::kBorder);
    auto content = box.reduced(12);
    const auto mark = content.removeFromRight(24).withSizeKeepingCentre(16, 16).toFloat();
    Icons::draw(g, selected ? Icon::Check : Icon::Circle, mark, selected ? theme::kWhite : theme::kMuted);
    paint::text(g, getTitle(), content.removeFromTop(20), Fonts::sans(kBodyPx, true), theme::kWhite);
    TextFlow(Fonts::sans(kSmallPx), kSmallLine, getHelpText(), static_cast<float>(content.getWidth()))
        .draw(g, content.getTopLeft().toFloat(), theme::kMuted, 2, true);
  }
};
}  // namespace

// The dialog's card: paints itself from the modal's state and hosts its
// controls.
class AudioSearchModal::Panel : public juce::Component {
public:
  explicit Panel(AudioSearchModal& owner)
      : owner_(owner),
        close_(Icon::X, kCloseBox, kCloseGlyph),
        description_(kBodyPx, static_cast<float>(kBodyLine), theme::kWhite, juce::Justification::centred),
        zone_("Choose an audio file"),
        search_(kSearchLabel, PillButton::Style::filled) {
    close_.setTitle("Close");
    close_.setColour(theme::kMuted);
    close_.onClick = [this] { owner_.dismiss(); };
    addAndMakeVisible(close_);
    close_.setTopLeftPosition(kWidth - kCloseInset - kCloseBox, kCloseInset);

    TextRun link = TextRun::plain("Learn more");
    link.href = kLearnMoreUrl;
    link.underline = true;
    description_.setText(RichText{TextRun::plain(juce::String::fromUTF8(kDescription)), link});
    description_.onLink = [](const juce::String& href) { juce::URL(href).launchInDefaultBrowser(); };
    description_.setWidth(kInner);
    addAndMakeVisible(description_);

    advanced_.setToggleable(true);
    advanced_.setHelpText("Advanced: Choose an instrument or search for a whole rig. " + juce::String(kFocusHint));
    advanced_.onClick = [this] {
      advanced_.setToggleState(!advanced_.getToggleState(), juce::dontSendNotification);
      sync();
    };
    addAndMakeVisible(advanced_);
    focus_.onCellClick = [this](int index) {
      const auto next = static_cast<InstrumentFocus>(index);
      if (next == owner_.focus_) return;
      owner_.focus_ = next;
      // Always start from the original stereo file, never the previous estimate.
      if (owner_.clip_ || owner_.stage_ == Stage::uploading) owner_.take(owner_.source_);
      else sync();
    };
    target_.onCellClick = [this](int index) {
      owner_.wholeRig_ = index == 1;
      if (owner_.stage_ == Stage::ready) owner_.error_.clear();
      sync();
    };
    mode_.onCellClick = [this](int index) {
      owner_.compare_ = index == 1;
      sync();
    };
    addChildComponent(focus_);
    addChildComponent(target_);
    addChildComponent(mode_);

    zone_.setHelpText(help::text(help::Key::browserAudioChoose));
    zone_.onClick = [this] { owner_.browse(); };
    addAndMakeVisible(zone_);

    search_.onClick = [this] { owner_.search(); };
    // As wide as its busy face, so the pill holds still when it changes.
    search_.setLoading(true);
    search_.setLabel(kSearchingLabel);
    searchWidth_ = search_.getWidth();
    search_.setLoading(false);
    addAndMakeVisible(search_);

    for (size_t i = 0; i < options_.size(); ++i) {
      auto& option = options_[i];
      option.setName("Rig " + juce::String(static_cast<int>(i + 1)));
      option.onClick = [this, i] {
        if (owner_.stage_ != Stage::review) return;
        owner_.selected_ = static_cast<int>(i);
        owner_.error_.clear();
        sync();
      };
      addChildComponent(option);
    }
    back_.onClick = [this] {
      if (!reviewing()) return;
      owner_.scope_.reset();
      owner_.rig_.cancel();
      owner_.setStage(Stage::ready);
    };
    apply_.setHelpText(kConfirm);
    apply_.onClick = [this] { owner_.applyRig(); };
    addChildComponent(back_);
    addChildComponent(apply_);
    sync();
  }

  void sync() {
    const bool review = reviewing();
    description_.setVisible(!review);
    advanced_.setVisible(!review);
    zone_.setVisible(!review);
    search_.setVisible(!review);
    const bool expanded = !review && advanced_.getToggleState();
    focus_.setVisible(expanded);
    target_.setVisible(expanded);
    mode_.setVisible(expanded && owner_.wholeRig_);
    back_.setVisible(review);
    apply_.setVisible(review);
    if (review) {
      layoutReview();
    } else {
      for (auto& option : options_) option.setVisible(false);
      layoutSearch();
    }
    repaint();
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, kCorner, theme::kSurface);
    paint::border(g, box, kCorner, theme::kBorder);

    // Title: the glyph and the name, centred as one row.
    const auto titleFont = Fonts::sans(kTitlePx, true);
    const auto title = reviewing() ? (owner_.compare_ ? "Choose a rig" : "Best rig") : kTitle;
    const float titleW = Fonts::width(titleFont, title);
    float x = (box.getWidth() - (kTitleIcon + kTitleGap + titleW)) / 2;
    Icons::draw(g, Icon::AudioLines,
                juce::Rectangle<float>(x, titleY_ + (kTitleLine - kTitleIcon) / 2.0f, kTitleIcon, kTitleIcon),
                theme::kWhite);
    paint::text(g, title,
                juce::Rectangle<float>(x + kTitleIcon + kTitleGap, static_cast<float>(titleY_), titleW + 1, kTitleLine)
                    .toNearestInt(),
                titleFont, theme::kWhite);

    if (reviewing()) {
      paint::text(g, owner_.clip_->name, {kCardPad, titleY_ + kTitleLine + 6, kInner, kSmallLine},
                  Fonts::sans(kSmallPx), theme::kMuted, juce::Justification::centred);
      paint::text(g, kConfirm, {kCardPad, confirmY_, kInner, kSmallLine}, Fonts::sans(kSmallPx), theme::kWhite,
                  juce::Justification::centred);
    } else {
      paintOptions(g);
      paintZone(g);
    }
    paintStatus(g);
  }

private:
  bool reviewing() const { return owner_.stage_ == Stage::review || owner_.stage_ == Stage::applying; }

  int statusHeight() const {
    const bool wrap = owner_.error_.isNotEmpty() &&
                      Fonts::width(Fonts::sans(kSmallPx), owner_.error_) > kInner - kStatusIcon - kStatusGap;
    return wrap ? 2 * kSmallLine : kSmallLine;
  }

  juce::String optionsSummary() const {
    if (advanced_.getToggleState() || (!owner_.wholeRig_ && owner_.focus_ == InstrumentFocus::fullMix)) return {};
    const auto focus = owner_.focus_ == InstrumentFocus::guitar ? "Guitar"
                     : owner_.focus_ == InstrumentFocus::bass ? "Bass" : "Full mix";
    const auto target = !owner_.wholeRig_ ? "Tones" : owner_.compare_ ? "Compare rigs" : "Best rig";
    return juce::String(focus) + " / " + target;
  }

  void layoutSearch() {
    const bool searching = owner_.stage_ == Stage::searching;
    search_.setLoading(searching);
    search_.setLabel(searching ? kSearchingLabel : kSearchLabel);
    search_.setSize(searchWidth_, search_.getHeight());
    search_.setEnabled(owner_.stage_ == Stage::ready);
    zone_.setEnabled(owner_.stage_ == Stage::empty || owner_.stage_ == Stage::ready);
    zone_.setMouseCursor(zone_.isEnabled() ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);

    description_.setTopLeftPosition(kCardPad, titleY_ + kTitleLine + kDescriptionTop);
    advanced_.setBounds(kCardPad, description_.getBottom() + 10, kInner, kOptionHeight);
    advanced_.setEnabled(!searching);
    const auto summary = optionsSummary();
    advanced_.setTitle(summary.isEmpty() ? juce::String("Advanced") : "Advanced, " + summary);
    int y = advanced_.getBottom() + 8;
    if (advanced_.getToggleState()) {
      auto row = [&](SegmentedText& control, int selected) {
        control.setEnabled(!searching);
        control.select(selected);
        control.setBounds(kWidth - kCardPad - control.getWidth(), y, control.getWidth(), kOptionHeight);
        y += kOptionHeight + kOptionGap;
      };
      row(focus_, static_cast<int>(owner_.focus_));
      y += kSmallLine + 8;
      row(target_, owner_.wholeRig_ ? 1 : 0);
      if (owner_.wholeRig_) {
        row(mode_, owner_.compare_ ? 1 : 0);
        y += kSmallLine + 8;
      }
      y += 6;
    }
    zoneBox_ = {kCardPad, y, kInner, advanced_.getToggleState() ? 100 : kZoneHeight};
    zone_.setBounds(zoneBox_);
    statusY_ = zoneBox_.getBottom() + kStatusTop;
    search_.setTopLeftPosition((kWidth - searchWidth_) / 2, statusY_ + statusHeight() + kButtonTop);
    setSize(kWidth, search_.getBottom() + kCardPad);
  }

  void layoutReview() {
    const bool busy = owner_.stage_ == Stage::applying;
    int y = titleY_ + kTitleLine + 6 + kSmallLine + 16;
    const auto& choices = owner_.rig_.choices();
    for (size_t i = 0; i < options_.size(); ++i) {
      auto& option = options_[i];
      option.setVisible(i < choices.size() && (owner_.compare_ || i == 0));
      if (!option.isVisible()) continue;
      option.showChoice(choices[i], owner_.selected_ == static_cast<int>(i));
      option.setEnabled(!busy);
      option.setBounds(kCardPad, y, kInner, kRigHeight);
      y += kRigHeight + 8;
    }
    statusY_ = y;
    confirmY_ = y + 8 + (owner_.error_.isEmpty() ? 0 : statusHeight());
    apply_.setLoading(busy);
    apply_.setLabel(busy ? "Applying" : "Apply rig");
    apply_.setEnabled(!busy && owner_.selected_ >= 0);
    back_.setLabel(busy ? "Cancel" : "Back");
    back_.setName(back_.getButtonText());
    y = confirmY_ + kSmallLine + 16;
    const int left = (kWidth - back_.getWidth() - 12 - apply_.getWidth()) / 2;
    back_.setTopLeftPosition(left, y + (apply_.getHeight() - back_.getHeight()) / 2);
    apply_.setTopLeftPosition(back_.getRight() + 12, y);
    setSize(kWidth, apply_.getBottom() + kCardPad);
  }

  void paintOptions(juce::Graphics& g) {
    auto area = advanced_.getBounds();
    const bool open = advanced_.getToggleState();
    Icons::draw(g, open ? Icon::ChevronDown : Icon::ChevronRight,
                area.removeFromLeft(20).withSizeKeepingCentre(14, 14).toFloat(), theme::kMuted);
    paint::text(g, "Advanced", area.removeFromLeft(92), Fonts::sans(13, true), theme::kWhite);
    if (!open) {
      paint::text(g, optionsSummary(), area, Fonts::sans(kSmallPx), theme::kMuted,
                  juce::Justification::centredRight);
      return;
    }
    const auto row = [&](const SegmentedText& control, const char* text, const char* hint = nullptr) {
      paint::text(g, text, {kCardPad, control.getY(), control.getX() - kCardPad, kOptionHeight},
                  Fonts::sans(13), theme::kWhite);
      if (hint)
        paint::text(g, hint, {kCardPad, control.getBottom() + kOptionGap, kInner, kSmallLine},
                    Fonts::sans(kSmallPx), theme::kMuted);
    };
    row(focus_, "Focus", kFocusHint);
    row(target_, "Find");
    if (owner_.wholeRig_) row(mode_, "Suggestions", owner_.compare_ ? kCompareHint : kBestHint);
  }

  void paintZone(juce::Graphics& g) {
    const auto zone = zoneBox_.toFloat();
    paint::fill(g, zone, kZoneCorner, kZoneFill);
    const bool problem = owner_.stage_ == Stage::empty && owner_.error_.isNotEmpty();
    paint::dashedBorder(g, zone, kZoneCorner, owner_.dragOver_ ? kZoneOver : problem ? kProblem : kZoneBorder, 1.0f);
    const auto content = zoneBox_.reduced(kZonePad);

    switch (owner_.stage_) {
      case Stage::review:
      case Stage::applying:
        return;
      case Stage::empty: {
        const int stackH = kZoneIcon + 4 + 6 + kBodyLine + 6 + kSmallLine;
        int y = content.getCentreY() - stackH / 2;
        Icons::draw(g, Icon::Upload,
                    juce::Rectangle<float>(kZoneIcon, kZoneIcon)
                        .withPosition(content.getCentreX() - kZoneIcon / 2.0f, static_cast<float>(y)),
                    theme::kMuted);
        y += kZoneIcon + 4 + 6;
        paint::text(g, kDropCopy, content.withY(y).withHeight(kBodyLine), Fonts::sans(kBodyPx), theme::kWhite,
                    juce::Justification::centred);
        y += kBodyLine + 6;
        paint::text(g, limitsCopy(), content.withY(y).withHeight(kSmallLine), Fonts::sans(kSmallPx), theme::kMuted,
                    juce::Justification::centred);
        break;
      }
      case Stage::uploading: {
        const int stackH = kSmallLine + kBarTop + kBarHeight;
        int y = content.getCentreY() - stackH / 2;
        const auto font = Fonts::sans(kSmallPx);
        const juce::String percent =
            juce::String::fromUTF8(" \xc2\xb7 ") + juce::String(juce::roundToInt(owner_.progress_ * 100)) + "%";
        const float percentW = Fonts::width(font, percent);
        // The name gives way; the percentage always shows.
        const float nameMax = static_cast<float>(content.getWidth()) - percentW;
        const auto label = (owner_.clip_ ? "Uploading " : "Preparing ") + owner_.pendingName_;
        const float shownW = std::min(nameMax, Fonts::width(font, label));
        const float left = content.getCentreX() - (shownW + percentW) / 2;
        paint::cssLine(g, label, left, static_cast<float>(y), kSmallLine, shownW, font,
                       theme::kWhite);
        paint::cssLine(g, percent, left + shownW, static_cast<float>(y), kSmallLine, percentW + 1, font, theme::kMuted);
        y += kSmallLine + kBarTop;
        const int barW = std::min(kBarMaxWidth, content.getWidth());
        const auto bar = juce::Rectangle<float>(content.getCentreX() - barW / 2.0f, static_cast<float>(y),
                                                static_cast<float>(barW), kBarHeight);
        paint::fill(g, bar, kBarHeight / 2.0f, kRaised);
        paint::fill(g, bar.withWidth(bar.getWidth() * juce::jlimit(0.0f, 1.0f, owner_.progress_)), kBarHeight / 2.0f,
                    theme::kWhite);
        break;
      }
      case Stage::ready:
      case Stage::searching: {
        if (!owner_.clip_) break;
        const auto& clip = *owner_.clip_;
        const int cardW = std::min(kClipMaxWidth, content.getWidth());
        const auto card = juce::Rectangle<int>(cardW, kWaveHeight + 2 * kClipPadY).withCentre(content.getCentre());
        paint::fill(g, card.toFloat(), kZoneCorner, kRaised);
        const auto inner = card.reduced(kClipPadX, kClipPadY);
        const auto timeFont = Fonts::mono(kTimePx);
        const auto time = AudioClip::timeLabel(clip.seconds);
        const int timeW = juce::roundToInt(std::ceil(Fonts::width(timeFont, time)));
        paint::text(g, time, inner.withWidth(timeW), timeFont, theme::kMuted);
        // The waveform: one bar per stretch of the clip, at least 4px tall.
        const auto wave = inner.withTrimmedLeft(timeW + kClipGap).toFloat();
        const auto bars = clip.peaks.size();
        if (bars == 0) break;
        const float pitch = wave.getWidth() / static_cast<float>(bars);
        const float barW = pitch * 0.6f;
        g.setColour(kWaveBar);
        for (size_t i = 0; i < bars; ++i) {
          const float h = std::max(4.0f, clip.peaks[i] * (wave.getHeight() - 3));
          g.fillRoundedRectangle(wave.getX() + static_cast<float>(i) * pitch, wave.getCentreY() - h / 2, barW, h,
                                 barW / 2);
        }
        break;
      }
    }
  }

  // The line under the zone: what went wrong, or the clip that is ready.
  void paintStatus(juce::Graphics& g) {
    juce::String text = owner_.error_;
    const bool problem = text.isNotEmpty();
    if (!problem && (owner_.stage_ == Stage::ready || owner_.stage_ == Stage::searching) && owner_.clip_) {
      text = owner_.clip_->name + " - " + AudioClip::sizeLabel(owner_.clip_->sourceBytes);
    }
    if (text.isEmpty()) return;
    const auto font = Fonts::sans(kSmallPx);
    const float room = static_cast<float>(getWidth() - 2 * kCardPad - kStatusIcon - kStatusGap);
    const float textW = std::min(room, Fonts::width(font, text));
    const float left = (getWidth() - (kStatusIcon + kStatusGap + textW)) / 2;
    Icons::draw(g, problem ? Icon::TriangleAlert : Icon::Check,
                juce::Rectangle<float>(left, statusY_ + (kSmallLine - kStatusIcon) / 2.0f, kStatusIcon, kStatusIcon),
                problem ? kProblem : kDone);
    const juce::Point<float> origin{left + kStatusIcon + kStatusGap, static_cast<float>(statusY_)};
    if (problem)
      TextFlow(font, kSmallLine, text, textW + 1).draw(g, origin, theme::kMuted, 2, true);
    else
      paint::cssLine(g, text, origin.x, origin.y, kSmallLine, textW + 1, font, theme::kMuted);
  }

  AudioSearchModal& owner_;
  IconButton close_;
  RichTextView description_;
  HitZone advanced_{"Advanced"};
  SegmentedText focus_{{{"Full mix", "Upload the full recording.", nullptr, 0},
                        {"Guitar", "Estimate guitar locally before upload. Other sounds may remain.", nullptr, 0},
                        {"Bass", "Estimate bass locally before upload. Other sounds may remain.", nullptr, 0}},
                       optionStyle(80)};
  SegmentedText target_{{{"Tones", "Browse individual matching tones.", nullptr, 0},
                         {"Whole rig", "Suggest a pedal and amp/cab chain.", nullptr, 0}},
                        optionStyle(120)};
  SegmentedText mode_{{{"Best", kBestHint, nullptr, 0}, {"Compare", kCompareHint, nullptr, 0}}, optionStyle(120)};
  HitZone zone_;
  PillButton search_;
  std::array<RigOption, 3> options_;
  PillButton back_{"Back", PillButton::Style::outline};
  PillButton apply_{"Apply rig", PillButton::Style::filled};
  juce::Rectangle<int> zoneBox_;
  const int titleY_ = kCardPad + kTitleTop;
  int statusY_ = 0, searchWidth_ = 0, confirmY_ = 0;
};

AudioSearchModal::AudioSearchModal(Backdrop backdrop, Services& services)
    : ModalLayer(std::move(backdrop)), services_(services), rig_(services) {
  setName(kTitle);
  setTitle(kTitle);
  setDescription(juce::String::fromUTF8(kDescription).trim());
  onEscape = [this] { dismiss(); };
  panel_ = std::make_unique<Panel>(*this);
  setContent(*panel_);
}

AudioSearchModal::~AudioSearchModal() = default;

void AudioSearchModal::dismiss() {
  // The host removes the dialog on the next message. Cancel immediately.
  scope_.reset();
  loader_.cancel();
  rig_.cancel();
  setEnabled(false);
  if (onDismiss) onDismiss();
}

void AudioSearchModal::setStage(Stage stage, juce::String error) {
  stage_ = stage;
  error_ = std::move(error);
  panel_->sync();
  if (error_.isNotEmpty()) help::announce(error_);
  else if (stage == Stage::ready && clip_) help::announce(clip_->name + " is ready. Press Search.");
  else if (stage == Stage::searching) help::announce("Searching");
  else if (stage == Stage::review)
    help::announce(juce::String(compare_ ? "Choose a rig. " : "Best rig selected. ") + kConfirm);
  else if (stage == Stage::applying) help::announce("Applying rig.");
}

void AudioSearchModal::setDragOver(bool over) {
  if (over == dragOver_) return;
  dragOver_ = over;
  panel_->repaint();
}

bool AudioSearchModal::isInterestedInFileDrag(const juce::StringArray&) {
  return isEnabled() && (stage_ == Stage::empty || stage_ == Stage::uploading || stage_ == Stage::ready);
}

void AudioSearchModal::filesDropped(const juce::StringArray& files, int, int) {
  setDragOver(false);
  if (!files.isEmpty()) take(juce::URL(juce::File(files[0])));
}

// One picker at a time; it is released once its callback has unwound.
void AudioSearchModal::browse() {
  if (chooser_ != nullptr || (stage_ != Stage::empty && stage_ != Stage::ready)) return;
#if JUCE_IOS
  // An app extension (the AUv3) may not open a window of its own: the picker
  // is presented over this one.
  juce::Component* parent = juce::SystemStats::isRunningInAppExtensionSandbox() ? getTopLevelComponent() : nullptr;
  chooser_ = std::make_unique<juce::FileChooser>("Choose a Recording", juce::File{}, AudioClip::wildcard(), true, false,
                                                 parent);
#else
  chooser_ = std::make_unique<juce::FileChooser>("Choose a Recording", juce::File{}, AudioClip::wildcard());
#endif
  const int flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
  juce::WeakReference<AudioSearchModal> self(this);
  chooser_->launchAsync(flags, [self](const juce::FileChooser& chooser) {
    if (self == nullptr) return;
    const auto picked = chooser.getURLResults();
    juce::MessageManager::callAsync([self, picked] {
      if (self == nullptr) return;
      self->chooser_.reset();
      if (!picked.isEmpty()) self->take(picked.getReference(0));
    });
  });
}

void AudioSearchModal::take(const juce::URL& file) {
  if (!isInterestedInFileDrag({})) return;
  scope_.reset();
  source_ = file;
  embedding_ = juce::var();
  clip_.reset();
  uploadId_.clear();
  progress_ = 0;
  pendingName_ = file.getLocalFile().getFileName();
  if (pendingName_.isEmpty()) pendingName_ = juce::URL::removeEscapeChars(file.getFileName());
  setStage(Stage::uploading);
  loader_.load(file, scope_.wrap([this](Result<AudioClip> clip) {
    if (!clip) return setStage(Stage::empty, fileErrorCopy());
    clip_ = std::move(*clip.value);
    panel_->repaint();
    stage(
        [this](float sent) {
          progress_ = sent;
          panel_->repaint();
        },
        [this](Result<juce::String> uploadId) {
          if (!uploadId) {
            clip_.reset();
            return setStage(Stage::empty, kUploadError);
          }
          uploadId_ = *uploadId;
          setStage(Stage::ready);
        });
  }), focus_);
}

void AudioSearchModal::stage(std::function<void(float)> progress, std::function<void(Result<juce::String>)> done) {
  std::function<void(float)> guarded;
  if (progress) guarded = scope_.wrap(std::move(progress));
  services_.session.stageAudio(clip_->wavName(), clip_->wav, std::move(guarded), scope_.wrap(std::move(done)));
}

void AudioSearchModal::search() {
  if (stage_ != Stage::ready || !clip_) return;
  setStage(Stage::searching);
  if (!embedding_.isVoid()) return showResults();
  if (uploadId_.isNotEmpty()) return embed();
  // The last attempt spent the upload: stage the clip again, then embed.
  stage(nullptr, [this](Result<juce::String> uploadId) {
    if (!uploadId) return setStage(Stage::ready, kSearchError);
    uploadId_ = *uploadId;
    embed();
  });
}

void AudioSearchModal::embed() {
  const auto uploadId = std::exchange(uploadId_, {});
  services_.session.embedAudio(uploadId, scope_.wrap([this](Result<juce::var> vector) {
    if (!vector) return setStage(Stage::ready, kSearchError);
    embedding_ = *vector;
    showResults();
  }));
}

void AudioSearchModal::showResults() {
  if (!wholeRig_) {
    AudioSearch found;
    found.clipName = clip_->name;
    found.embedding = embedding_;
    if (onSearch) onSearch(std::move(found));
    return;
  }
  rig_.find(embedding_, focus_, scope_.wrap([this](juce::String error) {
    if (error.isNotEmpty()) return setStage(Stage::ready, error);
    if (rig_.choices().empty()) return setStage(Stage::ready, "No rigs found. Try individual tones.");
    selected_ = compare_ ? -1 : 0;
    setStage(Stage::review);
  }));
}

void AudioSearchModal::applyRig() {
  if (stage_ != Stage::review || selected_ < 0) return;
  setStage(Stage::applying);
  rig_.apply(selected_, scope_.wrap([this](juce::String error) {
    if (error.isNotEmpty()) return setStage(Stage::review, error);
    if (onRigLoaded) onRigLoaded();
  }));
}

}  // namespace t3k::ui
