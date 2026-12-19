#include "PracticeBar.h"

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "services/AudioClip.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

namespace {
juce::String timeText(double seconds) {
  const int tenths = juce::roundToInt(seconds * 10);
  return AudioClip::timeLabel(tenths / 10.0) + "." + juce::String(tenths % 10);
}
}  // namespace

PracticeBar::Action::Action(const juce::String& label, const juce::String& hint) : Clickable(label) {
  setHelpText(hint);
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void PracticeBar::Action::paintButton(juce::Graphics& g, bool hover, bool downNow) {
  const auto bounds = getLocalBounds().toFloat();
  const bool active = getToggleState();
  const auto accent = getName() == "Record" ? theme::kBrandRed : theme::kBrandYellow;
  const auto fill = active ? accent : hover || downNow ? theme::kHighlight : theme::kSurfaceRaised;
  const auto text = active && accent != theme::kBrandRed ? theme::kBlack : theme::kWhite;
  paint::fill(g, bounds, 4, fill);
  paint::border(g, bounds, 4, active ? accent : theme::kBorder);
  paint::capText(g, getButtonText(), bounds, Fonts::mono(12), 12, isEnabled() ? text : theme::kSubtle);
}

PracticeBar::Timeline::Timeline(PracticeBar& owner) : bar(owner) {
  setTitle("Backing track position");
  setHelpText("Seek in the track. Left and right move one second. Shift moves a tenth.");
  setSliderStyle(juce::Slider::LinearBar);
  setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
  setRange(0, 1, 0.001);
  setTextValueSuffix(" seconds");
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(false);
  setScrollWheelEnabled(false);
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  onValueChange = [this] { bar.player.seek(getValue()); };
}

bool PracticeBar::Timeline::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::homeKey) setValue(0, juce::sendNotificationSync);
  else if (key.isKeyCode(juce::KeyPress::leftKey) || key.isKeyCode(juce::KeyPress::rightKey)) {
    const double by = key.getModifiers().isShiftDown() ? 0.1 : 1.0;
    setValue(getValue() + (key.isKeyCode(juce::KeyPress::rightKey) ? by : -by), juce::sendNotificationSync);
  } else return juce::Slider::keyPressed(key);
  return true;
}

void PracticeBar::Timeline::paint(juce::Graphics& g) {
  const auto& s = bar.display;
  if (s.duration <= 0) {
    g.setColour(theme::kMuted);
    g.setFont(Fonts::sans(13));
    g.drawText(s.loading ? "Loading backing track..." : "Load a local track or record the live rig",
               getLocalBounds(), juce::Justification::centred);
    return;
  }
  const auto x = [&](double seconds) { return juce::roundToInt(seconds * getWidth() / s.duration); };
  const int start = x(s.settings.a), end = x(s.settings.b), head = x(getValue());
  if (s.settings.loop) {
    g.setColour(theme::kBrandYellow.withAlpha(0.12f));
    g.fillRect(start, 0, end - start, getHeight());
  }
  for (size_t i = 0; i < s.peaks.size(); ++i) {
    const int px = static_cast<int>(i * static_cast<size_t>(getWidth()) / s.peaks.size());
    const int h = 2 + juce::roundToInt((getHeight() - 2) * s.peaks[i]);
    g.setColour(px < head ? theme::kWhite : theme::kMuted);
    g.fillRect(px, (getHeight() - h) / 2, 1, h);
  }
  g.setColour(theme::kBrandYellow);
  g.fillRect(start, 0, 1, getHeight());
  g.fillRect(end - 1, 0, 1, getHeight());
  g.setColour(theme::kWhite);
  g.fillRect(juce::jlimit(0, getWidth() - 2, head), 0, 2, getHeight());
}

PracticeBar::PracticeBar(PracticePlayer& p, UiClock& heartbeat)
    : player(p), clock(heartbeat), timeline(*this),
      load("Load", "Open a local WAV, AIFF or another supported audio file."),
      play("Play", "Play or pause the backing track. Recording continues while paused."),
      record("Record", "Choose a new WAV file to start recording the rig and backing. Stop to save."),
      a("Set A", "Set the loop start at the playhead."),
      b("Set B", "Set the loop end at the playhead. The minimum loop is 0.25 seconds."),
      loop("Loop", "Repeat the passage from A to B. Turn off to seek outside it."),
      slower("Slower", "Slow the backing by five percentage points without changing pitch."),
      faster("Faster", "Increase backing speed by five percentage points, up to 100%."),
      train("Train +5%", "Loop and add five percentage points on each repeat until full speed."),
      down("Key down", "Lower the backing by one semitone. Your input pitch stays the same."),
      up("Key up", "Raise the backing by one semitone. Your input pitch stays the same."),
      quieter("Quieter", "Turn the backing down. Output controls the whole mix."),
      louder("Louder", "Turn the backing up. Watch the output meters for clipping."),
      reduce("Reduce", "Cycle bass cut, centre guitar range cut and off. Other instruments can change too.") {
  a11y::makeGroup(*this, "Practice Mode");
  player.setEnabled(true);
  const auto place = [this](juce::Component& item, int x, int w, int y = 44) {
    addAndMakeVisible(item);
    item.setBounds(x, y, w, 26);
  };
  place(load, 244, 56, 9);
  place(play, 306, 62, 9);
  place(timeline, 382, 360, 9);
  place(record, 880, 120, 9);
  place(a, 24, 84);
  place(b, 114, 84);
  place(loop, 204, 54);
  place(slower, 276, 26);
  place(faster, 400, 26);
  place(train, 432, 86);
  place(down, 536, 26);
  place(up, 656, 26);
  place(quieter, 700, 26);
  place(louder, 824, 26);
  place(reduce, 868, 132);
  for (auto* button : {&play, &loop, &train, &record}) button->setToggleable(true);
  for (auto* button : {&slower, &faster, &down, &up, &quieter, &louder}) {
    button->setTitle(button->getName());
    button->setButtonText(button == &slower || button == &down || button == &quieter ? "-" : "+");
    button->setRepeatSpeed(450, 120);
  }
  load.onClick = [this] { choose(false); };
  play.onClick = [this] { player.play(!player.state().playing); tick(); };
  record.onClick = [this] {
    if (player.state().take == PracticePlayer::Take::idle) choose(true);
    else player.stopRecording();
    tick();
  };
  a.onClick = [this] {
    change([this](auto& s) {
      s.a = player.state().position;
      if (s.b < s.a + 0.25) s.b = display.duration;
    });
  };
  b.onClick = [this] { change([this](auto& s) { s.b = player.state().position; }); };
  loop.onClick = [this] { change([](auto& s) { s.loop = !s.loop; }); };
  train.onClick = [this] {
    change([](auto& s) {
      s.trainer = !s.trainer;
      if (s.trainer) {
        s.loop = true;
        if (s.speed == 100) s.speed = 75;
      }
    });
  };
  slower.onClick = [this] { change([](auto& s) { s.speed -= 5; }); };
  faster.onClick = [this] { change([](auto& s) { s.speed += 5; }); };
  down.onClick = [this] { change([](auto& s) { --s.semitones; }); };
  up.onClick = [this] { change([](auto& s) { ++s.semitones; }); };
  quieter.onClick = [this] { change([](auto& s) { s.volume -= 5; }); };
  louder.onClick = [this] { change([](auto& s) { s.volume += 5; }); };
  reduce.onClick = [this] {
    change([](auto& s) {
      using R = PracticePlayer::Reduction;
      s.reduction = s.reduction == R::none ? R::bass : s.reduction == R::bass ? R::guitar : R::none;
    });
  };
  setSize(1024, kHeight);
  clock.addListener(this);
  tick();
}

PracticeBar::~PracticeBar() {
  clock.removeListener(this);
  player.setEnabled(false);
}

std::unique_ptr<juce::AccessibilityHandler> PracticeBar::createAccessibilityHandler() {
  return a11y::groupHandler(*this);
}

void PracticeBar::change(const std::function<void(PracticePlayer::Settings&)>& edit) {
  auto s = player.state().settings;
  edit(s);
  player.configure(s);
  tick();
}

void PracticeBar::choose(bool recording) {
  if (chooser) return;
  const auto suggested = juce::File::getSpecialLocation(juce::File::userMusicDirectory)
                             .getNonexistentChildFile("TONE3000 take", ".wav");
  const auto filter = AudioClip::readsMp3() ? "*.wav;*.aif;*.aiff;*.mp3" : "*.wav;*.aif;*.aiff";
  chooser = std::make_unique<juce::FileChooser>(recording ? "Record to a new WAV" : "Load backing track",
      recording ? suggested : juce::File(), recording ? "*.wav" : filter);
  const auto mode = recording ? juce::FileBrowserComponent::saveMode : juce::FileBrowserComponent::openMode;
  chooser->launchAsync(mode | juce::FileBrowserComponent::canSelectFiles,
      [self = juce::Component::SafePointer(this), recording](const juce::FileChooser& picker) {
        juce::MessageManager::callAsync([self, recording, file = picker.getResult()] {
          if (self == nullptr) return;
          self->chooser.reset();
          if (file == juce::File()) return;
          if (recording) self->player.record(file.withFileExtension(".wav"));
          else self->player.load(file);
          self->tick();
        });
      });
}

void PracticeBar::tick() {
  auto next = player.state();
  const auto& s = next.settings;
  const bool loaded = next.duration > 0;
  using Take = PracticePlayer::Take;
  const bool recording = next.take == Take::recording;
  const bool idle = next.take == Take::idle;
  load.setEnabled(idle && !next.loading);
  record.setEnabled((idle || recording) && !next.loading);
  record.setToggleState(recording, juce::dontSendNotification);
  record.setButtonText(recording ? "Stop " + AudioClip::timeLabel(next.recorded)
                           : idle ? "Record WAV" : next.take == Take::opening ? "Starting..." : "Saving...");
  for (auto* item : {&play, &a, &b, &loop, &train, &reduce}) item->setEnabled(loaded);
  slower.setEnabled(loaded && s.speed > 50);
  faster.setEnabled(loaded && s.speed < 100);
  down.setEnabled(loaded && s.semitones > -12);
  up.setEnabled(loaded && s.semitones < 12);
  quieter.setEnabled(loaded && s.volume > 0);
  louder.setEnabled(loaded && s.volume < 100);
  play.setButtonText(next.playing ? "Pause" : "Play");
  play.setToggleState(next.playing, juce::dontSendNotification);
  loop.setToggleState(s.loop, juce::dontSendNotification);
  train.setToggleState(s.trainer, juce::dontSendNotification);
  a.setButtonText("A " + timeText(s.a));
  b.setButtonText("B " + timeText(s.b));
  using R = PracticePlayer::Reduction;
  reduce.setButtonText(s.reduction == R::bass ? "Reduce bass" : s.reduction == R::guitar ? "Reduce guitar" : "Reduce off");
  timeline.setEnabled(loaded);
  if (loaded && next.duration != display.duration) timeline.setRange(0, next.duration, 0.001);
  if (loaded && !timeline.isMouseButtonDown()) timeline.setValue(next.position, juce::dontSendNotification);
  const bool changed = display.name != next.name || display.message != next.message ||
      display.loading != next.loading || display.position != next.position || display.duration != next.duration ||
      display.settings.speed != s.speed || display.settings.semitones != s.semitones ||
      display.settings.volume != s.volume || display.settings.a != s.a || display.settings.b != s.b ||
      display.settings.loop != s.loop || display.peaks != next.peaks;
  display = std::move(next);
  if (changed) repaint();
}

void PracticeBar::paint(juce::Graphics& g) {
  g.fillAll(theme::kSurface);
  g.setColour(theme::kBorder);
  g.fillRect(0, 0, getWidth(), 1);
  g.setFont(Fonts::mono(12));
  g.setColour(theme::kBrandYellow);
  g.drawText("PRACTICE", 24, 4, 212, 16, juce::Justification::centredLeft);
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(13));
  g.drawText(display.message.isNotEmpty() ? display.message : display.name.isNotEmpty() ? display.name : "No track loaded",
             24, 20, 212, 17, juce::Justification::centredLeft);
  g.setFont(Fonts::mono(12));
  const auto& s = display.settings;
  g.drawText(timeText(display.position) + " / " + AudioClip::timeLabel(display.duration),
             744, 9, 134, 26, juce::Justification::centred);
  g.drawText("Speed " + juce::String(s.speed) + "%", 302, 44, 98, 26, juce::Justification::centred);
  g.drawText("Key " + juce::String(s.semitones) + " st", 562, 44, 94, 26, juce::Justification::centred);
  g.drawText("Track " + juce::String(s.volume) + "%", 726, 44, 98, 26, juce::Justification::centred);
}

}  // namespace t3k::ui
