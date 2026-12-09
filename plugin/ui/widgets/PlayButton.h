// The round play button on a tone card (the web cards' white disc): play
// when idle, a spinning arc while the tone loads, stop while it plays.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "widgets/Clickable.h"

namespace t3k::ui {

class PlayButton : public Clickable, private juce::Timer {
public:
  static constexpr int kSize = 28;
  enum class Mode { play, loading, stop };

  PlayButton();

  void setMode(Mode mode);
  Mode mode() const { return mode_; }

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
  void visibilityChanged() override { syncTimer(); }
  void parentHierarchyChanged() override { syncTimer(); }

private:
  static constexpr float kGlyph = 11;       // the triangle's and the square's box
  static constexpr float kSpinner = 14;     // the arc's diameter
  static constexpr float kSpinnerStroke = 2.0f;
  static constexpr double kTurnSeconds = 0.8;

  void timerCallback() override { repaint(); }
  // Spins only while loading and on screen.
  void syncTimer();

  Mode mode_ = Mode::play;
};

}  // namespace t3k::ui
