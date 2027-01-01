#include "LoopPanel.h"

#include <algorithm>

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "services/AudioDeviceStore.h"

namespace t3k::ui {
namespace {
constexpr char loopIcon[] = R"svg(<svg viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M17 2l4 4-4 4M21 6H7a4 4 0 0 0-4 4v2M7 22l-4-4 4-4M3 18h14a4 4 0 0 0 4-4v-2"/></svg>)svg";
constexpr char recordIcon[] = R"svg(<svg viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="2"><circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="4" fill="white"/></svg>)svg";
using Mode = InputLoop::Mode;
bool inProgress(Mode mode) { return mode == Mode::waiting || mode == Mode::printing; }
}

LoopPanel::LoopPanel(InputLoop& deck, const AudioDeviceStore& device)
    : input(loopIcon, ChromeIconButton::Tone::armed, help::Key::inputLevel),
      output(recordIcon, ChromeIconButton::Tone::armed, help::Key::outputLevel), deck_(deck), device_(device) {
  input.setComponentID("loopInput");
  input.setTitle("Input loop");
  input.setHelpText("Record a dry loop or open a WAV, AIFF or MIDI file. Play it through this rig.");
  output.setComponentID("loopOutput");
  output.setTitle("Record output loop");
  output.setHelpText("Capture one complete pass through the rig, starting on the next loop boundary.");
  input.onClick = [this] { toggle(false); };
  output.onClick = [this] { toggle(true); };
  primary_.setComponentID("loopTransport");
  file_.setComponentID("loopFile");
  clear_.setComponentID("loopClear");
  addAndMakeVisible(primary_);
  addAndMakeVisible(file_);
  addAndMakeVisible(clear_);
  primary_.setMetrics({12, 8, 13, 6});
  primary_.onClick = [this] { act(); };
  file_.onClick = [this] { choose(deck_.saved(out_) != nullptr); };
  clear_.onClick = [this] {
    if (confirming_) {
      notice_ = deck_.clear(out_) ? "" : "Wait until playback stops, then clear again.";
      confirming_ = false;
    } else {
      confirming_ = true;
    }
    timerCallback();
  };
  onDismiss = [this] {
    confirming_ = false;
    input.setOpen(false);
    output.setOpen(false);
  };
  setSize(388, 184);
}

LoopPanel::~LoopPanel() {
  stopTimer();
  deck_.stop();
  if (jobs_) jobs_->removeAllJobs(true, -1);
}

void LoopPanel::showButtons(bool show) {
  input.setVisible(show);
  output.setVisible(show);
  if (show) {
    timerCallback();
    startTimerHz(12);
  } else {
    stopTimer();
    dismiss();
    deck_.stop();
  }
}

void LoopPanel::toggle(bool outputPanel) {
  if (isOpen()) {
    dismiss();
    if (out_ == outputPanel) return;
  }
  out_ = outputPanel;
  notice_.clear();
  confirming_ = false;
  auto& button = out_ ? output : input;
  button.setOpen(true);
  setTitle(out_ ? "Record output loop" : "Input loop");
  open(button, out_ ? Align::right : Align::left, 72, 0, Placement::above);
  timerCallback();
}

juce::String LoopPanel::inputWarning() const {
  const auto& device = device_.state();
  if (device && device->micPermission == MicPermission::denied) return "Allow microphone access in system settings.";
  if (!device || !device->deviceOpen ||
      std::none_of(device->inputChannels.begin(), device->inputChannels.end(),
                   [](const AudioInputChannel& channel) { return channel.active; }))
    return "Select an audio input in System Settings.";
  if (!device->hearYourself) return "Input muted. Turn down speakers and enable Hear Yourself.";
  return {};
}

void LoopPanel::act() {
  confirming_ = false;
  notice_.clear();
  const auto s = deck_.status();
  if (out_) {
    if (s.hasPrint) choose(true);
    else if (inProgress(s.mode)) deck_.stop();
    else if (!deck_.printPass()) notice_ = "Start playback at Input first.";
  } else if (s.mode == Mode::recording) {
    if (!deck_.play()) notice_ = "Waiting for audio input.";
  } else if (s.mode != Mode::stopped) {
    deck_.stop();
  } else if (s.duration > 0) {
    if (!deck_.play()) notice_ = "Restore the original device sample rate.";
  } else if (inputWarning().isEmpty() && !deck_.record()) {
    notice_ = "Check your audio device.";
  }
  timerCallback();
}

void LoopPanel::choose(bool save) {
  if (busy_) return;
  confirming_ = false;
  const auto start = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
  chooser_ = std::make_unique<juce::FileChooser>(
      save ? "Save loop as WAV" : "Open an audio or MIDI file",
      save ? start.getNonexistentChildFile(out_ ? "Output loop" : "Input loop", ".wav") : start,
      save ? "*.wav" : "*.wav;*.aif;*.aiff;*.mid;*.midi");
  const auto options = juce::FileBrowserComponent::canSelectFiles |
                     (save ? juce::FileBrowserComponent::saveMode |
                             juce::FileBrowserComponent::warnAboutOverwriting
                           : juce::FileBrowserComponent::openMode);
  chooser_->launchAsync(options, [self = juce::Component::SafePointer<LoopPanel>(this), save, outputClip = out_]
                        (const juce::FileChooser& picker) {
    const auto target = picker.getResult();
    if (self && self->input.isVisible() && target != juce::File()) self->transfer(target, save, outputClip);
  });
}

void LoopPanel::transfer(const juce::File& path, bool save, bool outputClip) {
  const auto audio = deck_.saved(outputClip);
  if (save && (!audio || !path.hasFileExtension("wav"))) {
    notice_ = "Choose a .wav filename.";
    timerCallback();
    return;
  }
  busy_ = true;
  notice_.clear();
  timerCallback();
  if (!jobs_) jobs_ = std::make_unique<juce::ThreadPool>(1);
  jobs_->addJob([self = juce::Component::SafePointer<LoopPanel>(this), path, save, audio,
                 rate = deck_.status().rate, outputClip] {
    InputLoop::Audio loaded;
    auto result = save ? InputLoop::write(path, *audio) : InputLoop::read(path, rate, loaded);
    juce::MessageManager::callAsync([self, loaded, result, save, outputClip] {
      if (!self) return;
      self->busy_ = false;
      juce::String message;
      if (result.failed()) message = result.getErrorMessage();
      else if (save) message = "WAV saved.";
      else if (!self->deck_.load(loaded)) message = "Audio changed. Open the file again.";
      if (self->out_ == outputClip) self->notice_ = message;
      self->timerCallback();
    });
  });
}

void LoopPanel::timerCallback() {
  const auto s = deck_.status();
  const bool recording = s.mode == Mode::recording;
  const bool printing = inProgress(s.mode);
  const bool running = s.mode != Mode::stopped;
  const bool source = s.duration > 0;
  const bool wasRunning = input.isOn();
  input.setOn(running);
  output.setOn(printing || s.hasPrint);
  if (!isOpen()) return;
  const bool available = out_ ? s.hasPrint : source;
  const bool blocked = deck_.blocked() && (!out_ || !s.hasPrint);
  const auto warning = !out_ && !running && !source ? inputWarning() : juce::String();
  const bool ready = !busy_ && !blocked && warning.isEmpty();
  auto label = [](PillButton& button, juce::String caption) {
    if (button.getButtonText() != caption) button.setLabel(caption);
  };
  if (out_) {
    const auto pass = deck_.saved(true);
    const bool partial = pass && pass->frames != pass->audio.getNumSamples();
    title_ = partial ? "Partial pass" : s.hasPrint ? "Output recorded" : s.mode == Mode::waiting ? "Waiting for next loop"
             : printing ? "Recording output" : "Record one pass";
    detail_ = partial ? "Stopped early. Save the captured section or clear it."
              : s.hasPrint ? "Save this pass before closing the app."
              : printing ? "Stop keeps the audio recorded so far."
              : s.mode == Mode::playing ? "Starts at the next loop boundary."
                                        : "Play a loop at Input first.";
    label(primary_, s.hasPrint ? "Save WAV" : printing ? "Stop" : "Record pass");
    primary_.setEnabled(ready && (printing || s.hasPrint || s.mode == Mode::playing));
  } else {
    title_ = recording ? "Recording input" : source ? s.name : "Record or open a loop";
    detail_ = recording ? "Press Loop to play the phrase through the rig."
              : running ? "Adjust your tone. Record one pass at Output."
              : !source ? "WAV, AIFF or MIDI notes as a plucked string. Up to 60 s."
              : s.compatible ? "Press Play to replace live input. Save before closing."
                             : "Restore the original rate or save and reopen the WAV.";
    label(primary_, recording ? "Loop" : running ? "Stop" : source ? "Play" : "Record");
    label(file_, source ? "Save WAV" : "Open file");
    primary_.setEnabled(ready && (running || (s.rate > 0 && (!source || s.compatible))));
  }
  file_.setVisible(!out_);
  file_.setEnabled(!busy_ && !recording && (source || s.rate > 0));
  clear_.setVisible(available && (out_ || !recording));
  clear_.setEnabled(!busy_ && (out_ ? !printing : !running));
  label(clear_, confirming_ ? "Clear now" : "Clear");
  primary_.setBounds(18, 132, 112, 34);
  file_.setBounds(138, 132, 110, 34);
  clear_.setBounds(264, 132, 106, 34);
  if (blocked) detail_ = "Close the tuner or finish alignment first.";
  else if (busy_) detail_ = "Working…";
  else if (confirming_) detail_ = "Clear this audio? This cannot be undone.";
  else if (notice_.isNotEmpty()) detail_ = notice_;
  else if (warning.isNotEmpty()) detail_ = warning;
  const auto description = title_ + ". " + detail_;
  const bool changed = getDescription() != description;
  if (changed) setDescription(description);
  if (changed || running || wasRunning) repaint();
}

void LoopPanel::paint(juce::Graphics& g) {
  const auto s = deck_.status();
  paint::fill(g, getLocalBounds().toFloat(), theme::kPanelCorner, theme::kPanelBg);
  paint::text(g, out_ ? "OUTPUT LOOP" : "INPUT LOOP", {18,10,200,23}, Fonts::mono(11,true), theme::kMuted);
  const auto audio = deck_.saved(out_);
  const auto seconds = audio ? audio->frames / audio->rate : s.duration;
  paint::text(g, juce::String(seconds, 2) + " s", {249,10,121,23}, Fonts::mono(12,true), theme::kWhite,
              juce::Justification::centredRight);
  paint::text(g, title_, {18,34,352,28}, Fonts::sans(18,true), theme::kWhite);
  paint::text(g, detail_, {18,65,352,22}, Fonts::sans(12), theme::kMuted);
  const juce::Rectangle<float> rail(18, 103, 352, 4);
  paint::fill(g, rail, 2, theme::kHighlight);
  const double progress = s.mode == Mode::recording ? s.duration / InputLoop::maxSeconds
                          : s.mode == Mode::stopped || (out_ && audio) ? (audio ? 1.0 : 0.0)
                          : s.duration > 0 ? s.position / s.duration : 0.0;
  paint::fill(g, rail.withWidth(rail.getWidth() * static_cast<float>(progress)), 2, theme::kBrandYellow);
}
}
