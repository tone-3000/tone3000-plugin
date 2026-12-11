#include "AudioSearchField.h"

#include <algorithm>
#include <cmath>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {
const juce::Colour kChipFill{0xff323236};
const juce::Colour kButtonText{0xffd4d4d8};
const juce::Colour kRemoveGlyph{0xffa1a1aa};
const juce::Colour kFailedFill = juce::Colour(239, 68, 68).withAlpha(0.16f);
const juce::Colour kFailedText{0xfffee2e2};
const juce::Colour kFailedIcon{0xffef4444};
const juce::Colour kFailedRemove{0xfffca5a5};
const juce::Colour kFieldBorder{0xff333336};

// The Audio button
constexpr int kButtonPadX = 11, kButtonIcon = 14, kButtonGap = 6;
constexpr float kButtonPx = 13;
constexpr const char* kButtonLabel = "Audio";

// The field
constexpr int kFieldPadLeft = 16, kSearchIcon = 18, kSearchGap = 10;
// The chip
constexpr int kChipHeight = 24, kChipIcon = 16, kRemoveIcon = 14;
constexpr int kChipPadLeft = 12, kChipPadRight = 14, kChipGap = 8;
constexpr int kFailedPadLeft = 9, kFailedGap = 6, kRetryGap = 5;
constexpr int kNameMaxWidth = 200;
constexpr float kNamePx = 14, kFailedPx = 13;
// The × is a 14px glyph in a hit box as tall as the field.
constexpr int kRemoveHit = 28;
constexpr const char* kFailedCopy = "Search failed.";
constexpr const char* kRetryCopy = "Try Again";
}  // namespace

AudioButton::AudioButton() : Clickable(kButtonLabel) {
  setTitle("Search by Audio");
  setHelpText(help::text(help::Key::browserAudio));
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  const int w = kButtonPadX + kButtonIcon + kButtonGap +
                juce::roundToInt(std::ceil(Fonts::width(Fonts::sans(kButtonPx), kButtonLabel))) + kButtonPadX;
  setSize(w, kHeight);
}

void AudioButton::paintButton(juce::Graphics& g, bool highlighted, bool) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, box.getHeight() / 2, highlighted ? kChipFill.brighter(0.08f) : kChipFill);
  const auto icon = juce::Rectangle<float>(kButtonPadX, (box.getHeight() - kButtonIcon) / 2, kButtonIcon, kButtonIcon);
  Icons::draw(g, Icon::Upload, icon, kButtonText);
  paint::text(g, kButtonLabel, getLocalBounds().withTrimmedLeft(kButtonPadX + kButtonIcon + kButtonGap),
              Fonts::sans(kButtonPx), kButtonText);
}

AudioSearchField::AudioSearchField() {
  setTitle("Search by Audio");
  remove_.setTitle("Remove audio");
  remove_.setHelpText(help::text(help::Key::browserAudioRemove));
  remove_.onClick = [this] {
    if (onRemove) onRemove();
  };
  addAndMakeVisible(remove_);
  retry_.setTitle(kRetryCopy);
  retry_.setHelpText(help::text(help::Key::browserAudioRetry));
  retry_.onClick = [this] {
    if (onRetry) onRetry();
  };
  addChildComponent(retry_);
}

void AudioSearchField::setClip(const juce::String& name, State state) {
  if (name == name_ && state == state_) return;
  name_ = name;
  state_ = state;
  remove_.setTitle(state == State::failed ? "Clear error" : "Remove audio");
  retry_.setVisible(state == State::failed);
  layoutChip();
  repaint();
}

void AudioSearchField::setTrailingInset(int px) {
  if (px == trailingInset_) return;
  trailingInset_ = px;
  layoutChip();
}

void AudioSearchField::resized() { layoutChip(); }

// The chip hugs its content, up to the room between the magnifier and the
// Audio button; the name gives way first.
void AudioSearchField::layoutChip() {
  const int left = kFieldPadLeft + kSearchIcon + kSearchGap;
  const int room = std::max(0, getWidth() - left - trailingInset_ - kSearchGap);
  const int y = (getHeight() - kChipHeight) / 2;
  const bool failed = state_ == State::failed;
  const auto font = Fonts::sans(failed ? kFailedPx : kNamePx);
  const int padLeft = failed ? kFailedPadLeft : kChipPadLeft;
  const int gap = failed ? kFailedGap : kChipGap;
  const int fixed = padLeft + kChipIcon + gap + gap + kRemoveIcon + kChipPadRight;

  if (failed) {
    const int copyW = juce::roundToInt(std::ceil(Fonts::width(font, kFailedCopy)));
    const int retryW = juce::roundToInt(std::ceil(Fonts::width(font, kRetryCopy)));
    const int textW = std::min(copyW + kRetryGap + retryW, std::max(0, room - fixed));
    chip_ = {left, y, fixed + textW, kChipHeight};
    textBox_ = {left + padLeft + kChipIcon + gap, y, textW, kChipHeight};
    retry_.setBounds(textBox_.withLeft(std::min(textBox_.getRight(), textBox_.getX() + copyW + kRetryGap)));
    shownName_.clear();
  } else {
    const juce::String label = name_.isNotEmpty() ? name_ : juce::String("Audio clip");
    const int nameW = std::min({juce::roundToInt(std::ceil(Fonts::width(font, label))), kNameMaxWidth,
                                std::max(0, room - fixed)});
    chip_ = {left, y, fixed + nameW, kChipHeight};
    textBox_ = {left + padLeft + kChipIcon + gap, y, nameW, kChipHeight};
    shownName_ = label;
  }
  iconBox_ = {left + padLeft, y + (kChipHeight - kChipIcon) / 2, kChipIcon, kChipIcon};
  const int removeCentre = chip_.getRight() - kChipPadRight - kRemoveIcon / 2;
  remove_.setBounds(juce::Rectangle<int>(kRemoveHit, kRemoveHit).withCentre({removeCentre, getHeight() / 2}));
  repaint();
}

void AudioSearchField::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  const float radius = box.getHeight() / 2;
  paint::fill(g, box, radius, theme::kSurfaceRaised);
  paint::border(g, box, radius, kFieldBorder);
  Icons::draw(g, Icon::Search,
              juce::Rectangle<float>(kFieldPadLeft, (box.getHeight() - kSearchIcon) / 2, kSearchIcon, kSearchIcon),
              theme::kGray);

  const bool failed = state_ == State::failed;
  paint::fill(g, chip_.toFloat(), kChipHeight / 2.0f, failed ? kFailedFill : kChipFill);
  const auto icon = iconBox_.toFloat();
  if (failed) {
    Icons::draw(g, Icon::TriangleAlert, icon, kFailedIcon);
    const auto font = Fonts::sans(kFailedPx);
    paint::text(g, kFailedCopy, textBox_.withRight(retry_.getX()), font, kFailedText);
    // The retry link: white, underlined.
    const auto link = retry_.getBounds();
    paint::text(g, kRetryCopy, link, font, theme::kWhite);
    const float linkW = std::min(static_cast<float>(link.getWidth()), Fonts::width(font, kRetryCopy));
    g.fillRect(juce::Rectangle<float>(static_cast<float>(link.getX()), link.getCentreY() + kFailedPx * 0.55f, linkW, 1));
  } else {
    Icons::draw(g, Icon::AudioLines, icon, theme::kWhite);
    paint::text(g, shownName_, textBox_, Fonts::sans(kNamePx), theme::kWhite);
  }
  Icons::draw(g, Icon::X,
              juce::Rectangle<float>(kRemoveIcon, kRemoveIcon).withCentre(remove_.getBounds().toFloat().getCentre()),
              failed ? kFailedRemove : kRemoveGlyph);
}

}  // namespace t3k::ui
