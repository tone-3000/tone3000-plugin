#pragma once

#include <optional>

#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"
#include "widgets/SegmentedText.h"
#include "widgets/TextField.h"

namespace t3k::ui {

class RecordingButton : public IconButton, private UiClock::Listener, private UiPrefs::Listener,
                        private juce::Timer {
public:
  explicit RecordingButton(Services&);
  ~RecordingButton() override;

  // Only the panel can clear a take. Leave unavailable shortcuts to the host.
  bool start();
  bool save();
  void paintButton(juce::Graphics&, bool, bool) override;

  // The header reflows and, for keyboard use, picks the nearest visible
  // control when the recorder leaves the toolbar.
  std::function<void(bool returnFocus)> onVisibilityChanged;

private:
  // Enter starts a take. Its auto-repeat must not press Stop and clear.
  class ArmButton : public PillButton {
  public:
    using PillButton::PillButton;
    bool keyPressed(const juce::KeyPress&) override;
    bool keyStateChanged(bool) override;
    void focusLost(FocusChangeType) override;

  private:
    bool held_ = false;
  };

  class Panel : public Popover {
  public:
    Panel();
    void paint(juce::Graphics&) override;
    void resized() override;

    void setBars(bool enabled);
    juce::Result readPlan(Backend::BarTake&) const;
    void setEditing(bool enabled);

    SegmentedText mode, window;
    TextField bars, tempo, meter;
    SegmentedText countIn, click;
    PillButton folder{"Choose folder", PillButton::Style::outline};
    PillButton forget{"Off", PillButton::Style::outline};
    ArmButton arm{"Start recording", PillButton::Style::outline};
    PillButton save{"Save take", PillButton::Style::filled};
    juce::String status, duration, notice;
    juce::String destination;
    bool timed = false;
    float fill = 0;
  };

  void tick() override;
  void timerCallback() override;
  void completeTake();
  void showKeptTake();
  void report(const juce::String& message);
  bool takePending();
  void refresh();
  void syncVisibility();
  void prefChanged(const juce::String& key) override;
  void sharedPrefsChanged() override { syncVisibility(); }
  bool freeze();
  void pick(const juce::File& suggested);
  void write(const juce::File& target);
  void finish(const juce::String& message, bool saved);

  Services& services_;
  Panel panel_;
  Backend::BarTake plan_;
  Backend::BarPosition position_{};
  juce::File destination_;
  bool choosingFolder_ = false;
  bool confirmClear_ = false;
  int seconds_ = 60;
  int elapsed_ = -1;
  bool busy_ = false;
  bool retry_ = false;
  Backend::TakeWriter frozen_;
  Backend::TakeExport export_;
  bool returnFocus_ = false;
  std::shared_ptr<juce::TemporaryFile> archive_;  // iOS Files exports one document
#if JUCE_IOS
  juce::ScopedMessageBox share_;  // close before releasing the ZIP
#else
  std::unique_ptr<juce::FileChooser> chooser_;
  std::optional<juce::URL> picked_;
#endif
};

}  // namespace t3k::ui
