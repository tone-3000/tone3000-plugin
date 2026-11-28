#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "services/Services.h"
#include "widgets/PillButton.h"

namespace t3k::ui {

class RecorderBar : public juce::Component,
                    private UiClock::Listener,
                    private juce::ChangeListener {
public:
  static constexpr int kControlsHeight = 44;
  static constexpr int kExpandedHeight = 96;

  explicit RecorderBar(Services& services);
  ~RecorderBar() override;

  bool isAvailable() const { return available_; }
  int preferredHeight() const {
    return available_ ? (showWaveform_ ? kExpandedHeight : kControlsHeight) : 0;
  }
  std::function<void()> onHeightChanged;
  void paint(juce::Graphics& g) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  bool keyPressed(const juce::KeyPress&) override;

private:
  void tick() override;
  void changeListenerCallback(juce::ChangeBroadcaster*) override;
  void movePlayhead(float x);
  void refresh();
  void record();
  void startFreshTake();
  void chooseSave();
  void report(const juce::Result& result);

  Services& services_;
  PillButton record_{"Record", PillButton::Style::outline};
  PillButton stop_{"Stop", PillButton::Style::outline};
  PillButton play_{"Play", PillButton::Style::outline};
  PillButton save_{"Save WAV", PillButton::Style::outline};
  PillButton trim_{"Trim start: Off", PillButton::Style::outline};
  juce::Label status_;
  juce::AudioFormatManager formats_;
  std::unique_ptr<juce::AudioThumbnailCache> thumbnailCache_;
  std::unique_ptr<juce::AudioThumbnail> thumbnail_;
  juce::File waveformFile_;
  juce::Rectangle<int> waveformBounds_;
  juce::var liveWaveform_;
  double duration_ = 0, position_ = 0;
  bool playing_ = false, dragging_ = false;
  const bool available_;
  bool hasTake_ = false, saved_ = false, showWaveform_ = false;
  bool confirming_ = false;
  std::unique_ptr<juce::FileChooser> chooser_;
  juce::ScopedMessageBox confirmation_;
};

}  // namespace t3k::ui
