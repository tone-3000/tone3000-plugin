#include "RecorderBar.h"

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {
juce::String elapsed(double seconds) {
  const auto total = static_cast<juce::int64>(seconds);
  return juce::String(total / 60).paddedLeft('0', 2) + ":" +
         juce::String(total % 60).paddedLeft('0', 2);
}
}  // namespace

RecorderBar::RecorderBar(Services& services)
    : services_(services),
      available_(static_cast<bool>(services.backend.getRecorderState()["available"])) {
  if (!available_)
    return;
  setOpaque(true);
  setMouseClickGrabsKeyboardFocus(false);
  setTitle("Recording waveform");
  setHelpText("Waveform: click or drag to seek. Left and Right skip five seconds.");
  formats_.registerFormat(new juce::WavAudioFormat(), true);
  thumbnailCache_ = std::make_unique<juce::AudioThumbnailCache>(1);
  thumbnail_ = std::make_unique<juce::AudioThumbnail>(512, formats_, *thumbnailCache_);
  thumbnail_->addChangeListener(this);
  const PillButton::Metrics compact{12, 4, 12, 6};
  for (auto* button : {&record_, &stop_, &play_, &save_, &trim_}) {
    button->setMetrics(compact);
    addAndMakeVisible(*button);
  }
  record_.setHelpText("Record: start a new take.");
  stop_.setHelpText("Stop: finish recording or playback.");
  play_.setHelpText("Play or pause the recorded take at the playhead.");
  save_.setHelpText("Save WAV: choose a location for the recorded audio file.");
  record_.onClick = [this] { record(); };
  stop_.onClick = [this] {
    services_.backend.stopRecorder();
    if (hasTake_)
      services_.backend.seekRecording(0);
    refresh();
  };
  play_.onClick = [this] {
    if (playing_) {
      services_.backend.stopRecorder();
      refresh();
    } else
      report(services_.backend.playRecording());
  };
  save_.onClick = [this] { chooseSave(); };
  trim_.setHelpText(
      "Trim quiet audio at the start of the next take, keeping up to one second before the "
      "signal.");
  trim_.setClickingTogglesState(true);
  trim_.onClick = [this] {
    trim_.setLabel(trim_.getToggleState() ? "Trim start: On" : "Trim start: Off");
    resized();
  };
  status_.setTitle("Recording status");
  status_.setFont(Fonts::mono(12));
  status_.setJustificationType(juce::Justification::centredLeft);
  status_.setInterceptsMouseClicks(false, false);
  addAndMakeVisible(status_);
  refresh();
  services_.clock.addListener(this);
}

RecorderBar::~RecorderBar() {
  services_.clock.removeListener(this);
  if (thumbnail_)
    thumbnail_->removeChangeListener(this);
}

void RecorderBar::tick() {
  if (isShowing())
    refresh();
}

void RecorderBar::refresh() {
  const auto state = services_.backend.getRecorderState();
  const bool recording = static_cast<bool>(state["recording"]);
  const bool playing = static_cast<bool>(state["playing"]);
  const bool hasTake = static_cast<bool>(state["hasTake"]);
  if (!hasTake)
    saved_ = false;
  hasTake_ = hasTake;
  const bool showWaveform = recording || hasTake;
  if (showWaveform_ != showWaveform) {
    showWaveform_ = showWaveform;
    if (onHeightChanged)
      onHeightChanged();
  }
  const double previousPosition = position_, previousDuration = duration_;
  duration_ = static_cast<double>(state["duration"]);
  if (playing_ != playing) {
    playing_ = playing;
    play_.setLabel(playing ? "Pause" : "Play");
    resized();
  }
  if (!dragging_)
    position_ = static_cast<double>(state["position"]);
  liveWaveform_ = state["liveWaveform"];
  const auto path = state["file"].toString();
  const auto file = path.isEmpty() ? juce::File() : juce::File(path);
  if (file != waveformFile_) {
    waveformFile_ = file;
    thumbnail_->setSource(file == juce::File() ? nullptr : new juce::FileInputSource(file));
  }
  setWantsKeyboardFocus(duration_ > 0 && file != juce::File());
  juce::String message;
  const auto error = state["error"].toString();
  if (error.isNotEmpty())
    message = error;
  else if (recording)
    message = "Recording " + elapsed(duration_);
  else if (playing)
    message = "Playing " + elapsed(position_) + " / " + elapsed(duration_);
  else if (hasTake)
    message =
        elapsed(position_) + " / " + elapsed(duration_) + (saved_ ? "  Saved" : "  Not saved");
  else if (static_cast<bool>(state["trimmedEmpty"]))
    message = "No signal above the trim threshold";
  status_.setText(message, juce::dontSendNotification);
  status_.setColour(juce::Label::textColourId, recording ? theme::kBrandRed : theme::kMuted);
  record_.setEnabled(!recording && !confirming_ && chooser_ == nullptr);
  stop_.setEnabled(recording || playing || position_ > 0);
  play_.setEnabled(hasTake && !recording);
  save_.setEnabled(hasTake && !recording && chooser_ == nullptr);
  trim_.setEnabled(!recording && !confirming_);
  if (recording || previousPosition != position_ || previousDuration != duration_)
    repaint(waveformBounds_);
}

void RecorderBar::report(const juce::Result& result) {
  if (result.failed())
    services_.toast.show(result.getErrorMessage());
  refresh();
}

void RecorderBar::record() {
  if (hasTake_ && !saved_) {
    if (confirming_)
      return;
    confirming_ = true;
    refresh();
    juce::Component::SafePointer<RecorderBar> self(this);
    const auto options =
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::QuestionIcon)
            .withTitle("Start a new take?")
            .withMessage("The current take has not been saved. Starting a new take replaces it.")
            .withButton("Start new take")
            .withButton("Keep take")
            .withAssociatedComponent(this);
    confirmation_ = juce::AlertWindow::showScopedAsync(options, [self](int result) {
      if (self == nullptr)
        return;
      self->confirming_ = false;
      if (result == 1)
        self->startFreshTake();
      else
        self->refresh();
    });
    return;
  }
  startFreshTake();
}

void RecorderBar::startFreshTake() {
  const auto result = services_.backend.startRecording(trim_.getToggleState());
  if (result.wasOk())
    saved_ = false;
  report(result);
}

void RecorderBar::chooseSave() {
  if (chooser_ != nullptr)
    return;
  const auto name = "TONE3000-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".wav";
  const auto initial =
      juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(name);
  chooser_ = std::make_unique<juce::FileChooser>("Save recording", initial, "*.wav");
  refresh();
  juce::Component::SafePointer<RecorderBar> self(this);
  const int chooserFlags = juce::FileBrowserComponent::saveMode |
                           juce::FileBrowserComponent::canSelectFiles |
                           juce::FileBrowserComponent::warnAboutOverwriting;
  chooser_->launchAsync(chooserFlags, [self](const juce::FileChooser& chooser) {
    const auto destination = chooser.getResult();
    juce::MessageManager::callAsync([self, destination] {
      if (self == nullptr)
        return;
      self->chooser_.reset();
      if (destination == juce::File()) {
        self->refresh();
        return;
      }
      const auto result = self->services_.backend.saveRecording(destination);
      if (result.wasOk()) {
        self->saved_ = true;
        self->services_.toast.show("Recording saved");
      }
      self->report(result);
    });
  });
}

void RecorderBar::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  paint::hairlineH(g, 0, static_cast<float>(getWidth()), static_cast<float>(getHeight() - 1),
                   theme::kBorder);
  if (waveformBounds_.isEmpty())
    return;
  const auto area = waveformBounds_.toFloat();
  if (const auto* live = liveWaveform_.getArray()) {
    const float step = area.getWidth() / 250.0f;
    const float centre = area.getCentreY();
    const float gain = (area.getHeight() - 8) * 0.5f;
    g.setColour(theme::kBorder);
    g.drawHorizontalLine(juce::roundToInt(centre), area.getX(), area.getRight());
    g.setColour(theme::kBrandRed);
    for (int i = 0; i + 1 < live->size(); i += 2) {
      const float top =
          centre - gain * juce::jlimit(0.0f, 1.0f, static_cast<float>((*live)[i + 1]));
      const float bottom =
          centre - gain * juce::jlimit(-1.0f, 0.0f, static_cast<float>((*live)[i]));
      g.fillRect(area.getX() + (i / 2) * step, top, step, std::max(1.0f, bottom - top));
    }
    return;
  }
  if (duration_ > 0 && thumbnail_ && thumbnail_->getNumChannels() > 0) {
    g.setColour(theme::kSurface);
    g.fillRoundedRectangle(area, 4);
    const float x = area.getX() + area.getWidth() * static_cast<float>(juce::jlimit(
                                                        0.0, 1.0, position_ / duration_));
    g.setColour(theme::kBrandYellow.withAlpha(0.1f));
    g.fillRect(area.withRight(x));
    g.setColour(theme::kWhite);
    thumbnail_->drawChannels(g, waveformBounds_.reduced(1, 4), 0, duration_, 1.0f);
    g.setColour(theme::kBrandYellow);
    g.drawVerticalLine(juce::roundToInt(x), area.getY(), area.getBottom());
    g.setColour(hasKeyboardFocus(false) ? theme::kBrandYellow : theme::kBorder);
    g.drawRoundedRectangle(area, 4, 1);
  }
}

void RecorderBar::resized() {
  auto bounds = getLocalBounds();
  auto area = bounds.removeFromTop(kControlsHeight).reduced(24, 0);
  waveformBounds_ = bounds.reduced(24, 6);
  for (auto* button : {&record_, &stop_, &play_, &save_, &trim_}) {
    const int width = button->getWidth();
    button->setBounds(area.removeFromLeft(width).withSizeKeepingCentre(width, button->getHeight()));
    area.removeFromLeft(8);
  }
  area.removeFromLeft(8);
  status_.setBounds(area);
}

void RecorderBar::changeListenerCallback(juce::ChangeBroadcaster*) {
  repaint(waveformBounds_);
}

void RecorderBar::movePlayhead(float x) {
  position_ =
      duration_ *
      juce::jlimit(0.0, 1.0,
                   static_cast<double>((x - waveformBounds_.getX()) / waveformBounds_.getWidth()));
  repaint(waveformBounds_);
}

void RecorderBar::mouseDown(const juce::MouseEvent& event) {
  if (!event.mods.isLeftButtonDown() || waveformFile_ == juce::File() || duration_ <= 0 ||
      !waveformBounds_.contains(event.getPosition()))
    return;
  grabKeyboardFocus();
  dragging_ = true;
  movePlayhead(event.position.x);
}

void RecorderBar::mouseDrag(const juce::MouseEvent& event) {
  if (dragging_)
    movePlayhead(event.position.x);
}

void RecorderBar::mouseUp(const juce::MouseEvent&) {
  if (!dragging_)
    return;
  dragging_ = false;
  report(services_.backend.seekRecording(position_));
}

bool RecorderBar::keyPressed(const juce::KeyPress& key) {
  if (waveformFile_ == juce::File() || duration_ <= 0)
    return false;
  double position = position_;
  const auto code = key.getKeyCode();
  if (code == juce::KeyPress::leftKey)
    position -= 5;
  else if (code == juce::KeyPress::rightKey)
    position += 5;
  else if (code == juce::KeyPress::homeKey)
    position = 0;
  else if (code == juce::KeyPress::endKey)
    position = duration_;
  else
    return false;
  report(services_.backend.seekRecording(juce::jlimit(0.0, duration_, position)));
  return true;
}

}  // namespace t3k::ui
