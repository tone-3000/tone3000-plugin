#pragma once

#include <optional>

#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

class RecordingButton : public IconButton, private UiClock::Listener {
public:
  explicit RecordingButton(Services&);
  ~RecordingButton() override;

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
  std::unique_ptr<juce::FileChooser> chooser_;
  std::optional<juce::URL> picked_;
  bool returnFocus_ = false;
  std::shared_ptr<juce::TemporaryFile> archive_;  // iOS Files exports one document
};

}  // namespace t3k::ui
