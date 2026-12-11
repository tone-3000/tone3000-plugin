#include "AudioSearchModal.h"

#include <algorithm>
#include <cmath>

#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"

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
constexpr int kZoneTop = 20, kZoneHeight = 120, kZoneCorner = 8, kZonePad = 14;
constexpr int kZoneIcon = 22;
constexpr int kBarMaxWidth = 280, kBarHeight = 3, kBarTop = 12;
constexpr int kClipMaxWidth = 300, kClipPadX = 12, kClipPadY = 8, kClipGap = 12, kWaveHeight = 36;
constexpr int kStatusTop = 8, kStatusIcon = 14, kStatusGap = 6;
constexpr int kButtonTop = 20;

const juce::Colour kZoneFill{0xff1c1c1e};
const juce::Colour kZoneBorder = juce::Colour(235, 235, 245).withAlpha(0.30f);
const juce::Colour kZoneOver{0xff00e676};
const juce::Colour kProblem{0xffef4444};
const juce::Colour kDone{0xff00d13b};
const juce::Colour kRaised{0xff2c2c2e};
const juce::Colour kWaveBar{0xff8d8d93};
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
    close_.onClick = [this] {
      if (owner_.onDismiss) owner_.onDismiss();
    };
    addAndMakeVisible(close_);

    TextRun link = TextRun::plain("Learn more");
    link.href = kLearnMoreUrl;
    link.underline = true;
    description_.setText(RichText{TextRun::plain(juce::String::fromUTF8(kDescription)), link});
    description_.onLink = [](const juce::String& href) { juce::URL(href).launchInDefaultBrowser(); };
    addAndMakeVisible(description_);

    zone_.setHelpText(help::text(help::Key::browserAudioChoose));
    zone_.onClick = [this] { owner_.browse(); };
    addAndMakeVisible(zone_);

    search_.onClick = [this] { owner_.search(); };
    // As wide as its busy face, so the pill holds still when it changes.
    search_.setLoading(true);
    search_.setLabel(kSearchingLabel);
    searchWidth_ = search_.getWidth();
    search_.setLoading(false);
    search_.setLabel(kSearchLabel);
    search_.setSize(searchWidth_, search_.getHeight());
    addAndMakeVisible(search_);

    const int inner = kWidth - 2 * kCardPad;
    description_.setWidth(inner);
    int y = kCardPad + kTitleTop;
    titleY_ = y;
    y += kTitleLine + kDescriptionTop;
    description_.setTopLeftPosition(kCardPad, y);
    y += description_.getHeight() + kZoneTop;
    zoneBox_ = {kCardPad, y, inner, kZoneHeight};
    zone_.setBounds(zoneBox_);
    y += kZoneHeight + kStatusTop;
    statusY_ = y;
    y += kSmallLine + kButtonTop;
    search_.setTopLeftPosition((kWidth - search_.getWidth()) / 2, y);
    y += search_.getHeight() + kCardPad;
    setSize(kWidth, y);
    close_.setTopLeftPosition(kWidth - kCloseInset - kCloseBox, kCloseInset);
    sync();
  }

  // The controls follow the modal's state.
  void sync() {
    const bool searching = owner_.stage_ == Stage::searching;
    search_.setLabel(searching ? kSearchingLabel : kSearchLabel);
    search_.setLoading(searching);
    search_.setSize(searchWidth_, search_.getHeight());
    search_.setEnabled(owner_.stage_ == Stage::ready);
    // A press while a file is being handled must not open the picker under it.
    zone_.setEnabled(owner_.stage_ == Stage::empty || owner_.stage_ == Stage::ready);
    zone_.setMouseCursor(zone_.isEnabled() ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    repaint();
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, kCorner, theme::kSurface);
    paint::border(g, box, kCorner, theme::kBorder);

    // Title: the glyph and the name, centred as one row.
    const auto titleFont = Fonts::sans(kTitlePx, true);
    const float titleW = Fonts::width(titleFont, kTitle);
    float x = (box.getWidth() - (kTitleIcon + kTitleGap + titleW)) / 2;
    Icons::draw(g, Icon::AudioLines,
                juce::Rectangle<float>(x, titleY_ + (kTitleLine - kTitleIcon) / 2.0f, kTitleIcon, kTitleIcon),
                theme::kWhite);
    paint::text(g, kTitle,
                juce::Rectangle<float>(x + kTitleIcon + kTitleGap, static_cast<float>(titleY_), titleW + 1, kTitleLine)
                    .toNearestInt(),
                titleFont, theme::kWhite);

    paintZone(g);
    paintStatus(g);
  }

private:
  void paintZone(juce::Graphics& g) {
    const auto zone = zoneBox_.toFloat();
    paint::fill(g, zone, kZoneCorner, kZoneFill);
    const bool problem = owner_.stage_ == Stage::empty && owner_.problem_ != Problem::none;
    paint::dashedBorder(g, zone, kZoneCorner, owner_.dragOver_ ? kZoneOver : problem ? kProblem : kZoneBorder, 1.0f);
    const auto content = zoneBox_.reduced(kZonePad);

    switch (owner_.stage_) {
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
        const float shownW = std::min(nameMax, Fonts::width(font, "Uploading " + owner_.pendingName_));
        const float left = content.getCentreX() - (shownW + percentW) / 2;
        paint::cssLine(g, "Uploading " + owner_.pendingName_, left, static_cast<float>(y), kSmallLine, shownW, font,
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
    juce::String text;
    bool problem = true;
    if (owner_.stage_ == Stage::empty && owner_.problem_ == Problem::file) text = fileErrorCopy();
    else if (owner_.stage_ == Stage::empty && owner_.problem_ == Problem::upload) text = kUploadError;
    else if (owner_.stage_ == Stage::ready && owner_.problem_ == Problem::search) text = kSearchError;
    else if ((owner_.stage_ == Stage::ready || owner_.stage_ == Stage::searching) && owner_.clip_) {
      text = owner_.clip_->name + " - " + AudioClip::sizeLabel(owner_.clip_->sourceBytes);
      problem = false;
    }
    if (text.isEmpty()) return;
    const auto font = Fonts::sans(kSmallPx);
    const float room = static_cast<float>(getWidth() - 2 * kCardPad - kStatusIcon - kStatusGap);
    const float textW = std::min(room, Fonts::width(font, text));
    const float left = (getWidth() - (kStatusIcon + kStatusGap + textW)) / 2;
    Icons::draw(g, problem ? Icon::TriangleAlert : Icon::Check,
                juce::Rectangle<float>(left, statusY_ + (kSmallLine - kStatusIcon) / 2.0f, kStatusIcon, kStatusIcon),
                problem ? kProblem : kDone);
    paint::cssLine(g, text, left + kStatusIcon + kStatusGap, static_cast<float>(statusY_), kSmallLine, textW + 1, font,
                   theme::kMuted);
  }

  AudioSearchModal& owner_;
  IconButton close_;
  RichTextView description_;
  HitZone zone_;
  PillButton search_;
  juce::Rectangle<int> zoneBox_;
  int titleY_ = 0, statusY_ = 0, searchWidth_ = 0;
};

AudioSearchModal::AudioSearchModal(Backdrop backdrop, Services& services)
    : ModalLayer(std::move(backdrop)), services_(services) {
  setName(kTitle);
  setTitle(kTitle);
  setDescription(juce::String::fromUTF8(kDescription).trim());
  onEscape = [this] {
    if (onDismiss) onDismiss();
  };
  panel_ = std::make_unique<Panel>(*this);
  setContent(*panel_);
}

AudioSearchModal::~AudioSearchModal() = default;

void AudioSearchModal::setStage(Stage stage, Problem problem) {
  stage_ = stage;
  problem_ = problem;
  refresh();
  if (problem == Problem::file) help::announce(fileErrorCopy());
  else if (problem == Problem::upload) help::announce(kUploadError);
  else if (problem == Problem::search) help::announce(kSearchError);
  else if (stage == Stage::ready && clip_) help::announce(clip_->name + " is ready. Press Search.");
  else if (stage == Stage::searching) help::announce("Searching");
}

void AudioSearchModal::setDragOver(bool over) {
  if (over == dragOver_) return;
  dragOver_ = over;
  refresh();
}

void AudioSearchModal::refresh() {
  if (panel_) panel_->sync();
}

void AudioSearchModal::filesDropped(const juce::StringArray& files, int, int) {
  setDragOver(false);
  if (!files.isEmpty()) take(juce::URL(juce::File(files[0])));
}

// One picker at a time; it is released once its callback has unwound.
void AudioSearchModal::browse() {
  if (chooser_ != nullptr || stage_ == Stage::uploading || stage_ == Stage::searching) return;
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
  if (stage_ == Stage::searching) return;
  scope_.reset();
  clip_.reset();
  uploadId_.clear();
  progress_ = 0;
  pendingName_ = file.getLocalFile().getFileName();
  if (pendingName_.isEmpty()) pendingName_ = juce::URL::removeEscapeChars(file.getFileName());
  setStage(Stage::uploading);
  loader_.load(file, scope_.wrap([this](Result<AudioClip> clip) {
    if (!clip) return setStage(Stage::empty, Problem::file);
    clip_ = std::move(*clip.value);
    stage(
        [this](float sent) {
          progress_ = sent;
          refresh();
        },
        [this](Result<juce::String> uploadId) {
          if (!uploadId) {
            clip_.reset();
            return setStage(Stage::empty, Problem::upload);
          }
          uploadId_ = *uploadId;
          setStage(Stage::ready);
        });
  }));
}

void AudioSearchModal::stage(std::function<void(float)> progress, std::function<void(Result<juce::String>)> done) {
  std::function<void(float)> guarded;
  if (progress) guarded = scope_.wrap(std::move(progress));
  services_.session.stageAudio(clip_->wavName(), clip_->wav, std::move(guarded), scope_.wrap(std::move(done)));
}

void AudioSearchModal::search() {
  if (stage_ != Stage::ready || !clip_) return;
  setStage(Stage::searching);
  if (uploadId_.isNotEmpty()) return embed();
  // The last attempt spent the upload: stage the clip again, then embed.
  stage(nullptr, [this](Result<juce::String> uploadId) {
    if (!uploadId) return setStage(Stage::ready, Problem::search);
    uploadId_ = *uploadId;
    embed();
  });
}

void AudioSearchModal::embed() {
  const auto uploadId = std::exchange(uploadId_, {});
  services_.session.embedAudio(uploadId, scope_.wrap([this](Result<juce::var> vector) {
    if (!vector) return setStage(Stage::ready, Problem::search);
    AudioSearch found;
    found.clipName = clip_->name;
    found.embedding = *vector;
    if (onSearch) onSearch(std::move(found));
  }));
}

}  // namespace t3k::ui
