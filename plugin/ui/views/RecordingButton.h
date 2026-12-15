#pragma once

#include <optional>

#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

class RecordingButton : public IconButton, private UiClock::Listener, private UiPrefs::Listener {
public:
  explicit RecordingButton(Services&);
  ~RecordingButton() override;

  // The header reflows and, for keyboard use, picks the nearest visible
  // control when the recorder leaves the toolbar.
  std::function<void(bool returnFocus)> onVisibilityChanged;

private:
  class Panel : public Popover {
  public:
    Panel();
    void paint(juce::Graphics&) override;
    void resized() override;

    SegmentedText window;
    PillButton arm{"Start recording", PillButton::Style::outline};
    PillButton save{"Save take", PillButton::Style::filled};
    juce::String status, duration;
    float fill = 0;
  };

  void tick() override;
  void refresh();
  void syncVisibility();
  void prefChanged(const juce::String& key) override;
  void sharedPrefsChanged() override { syncVisibility(); }
  void save();
  void pick(const juce::File& suggested);
  void write(const juce::File& target);
  void finish(const juce::String& message, bool saved);

  Services& services_;
  Panel panel_;
  int seconds_ = 60;
  int elapsed_ = -1;
  bool busy_ = false;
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
