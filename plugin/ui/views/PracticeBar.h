#pragma once

#include <functional>
#include <memory>

#include "PracticePlayer.h"
#include "services/UiClock.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

class PracticeBar : public juce::Component, private UiClock::Listener {
public:
  static constexpr int kHeight = 80;
  PracticeBar(PracticePlayer&, UiClock&);
  ~PracticeBar() override;
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
  void paint(juce::Graphics&) override;

private:
  class Action : public Clickable {
  public:
    Action(const juce::String& name, const juce::String& hint);
    void paintButton(juce::Graphics&, bool, bool) override;
  };

  class Timeline : public juce::Slider {
  public:
    explicit Timeline(PracticeBar&);
    void paint(juce::Graphics&) override;
    bool keyPressed(const juce::KeyPress&) override;

  private:
    PracticeBar& bar;
  };

  void tick() override;
  void choose(bool recording);
  void change(const std::function<void(PracticePlayer::Settings&)>& edit);

  PracticePlayer& player;
  UiClock& clock;
  PracticePlayer::State display;
  std::unique_ptr<juce::FileChooser> chooser;
  Timeline timeline;
  Action load, play, record, a, b, loop, slower, faster, train, down, up, quieter, louder, reduce;
};

}  // namespace t3k::ui
