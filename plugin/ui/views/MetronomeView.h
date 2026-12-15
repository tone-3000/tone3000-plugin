// The metronome takeover, laid out like the tuner (TunerView): six tapered
// bars a side that flash blue → yellow → red on each beat, alternating left
// and right, with the current BPM, the tempo and volume knobs and
// power in the column between them. Replaces the whole meters + chain band.
// Keys: the knobs are ordinary detented knobs (a focused one takes the
// arrows, one BPM / one % a press); with nothing focused Up / Down still
// step the tempo; Space starts / stops in standalone only; Escape closes it
// like any screen (PluginRoot::closeFrontScreen).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "core/BeatPulse.h"
#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/ParamControls.h"

namespace t3k::ui {

class MetronomeView : public juce::Component, private UiClock::Listener {
public:
  explicit MetronomeView(Services& services);
  ~MetronomeView() override;

  // The top-right ✕ (the header's metronome button also closes).
  std::function<void()> onClose;

  void paint(juce::Graphics& g) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress& key) override;
  // Where the keyboard lands when the view opens from a focused control.
  void focusTempo() { tempo_.grabKeyboardFocus(); }

private:
  void tick() override;
  void setAnimating(bool on);
  static void placeScaled(juce::Component& button, int x, int y);
  void paintBars(juce::Graphics& g, bool left, juce::Rectangle<int> row) const;
  void paintReadout(juce::Graphics& g) const;

  IconButton close_;
  ParamPowerButton power_;
  ParamKnob tempo_, volume_;
  Backend& backend_;
  UiClock& clock_;
  const bool standalone_;  // from the chain store, as SettingsScreen reads it
  BeatPulse pulse_;
  int lit_ = 0;  // bars lit on side litLeft_, as last painted
  bool litLeft_ = true;
  juce::Rectangle<int> leftRow_, rightRow_, centre_;
};

}  // namespace t3k::ui
