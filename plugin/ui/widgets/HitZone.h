// An invisible button: the press, keyboard and screen-reader behaviour of a
// Clickable over an area its parent paints (the × and link inside a chip, a
// drop zone that also opens a file picker).
#pragma once

#include "widgets/Clickable.h"

namespace t3k::ui {

class HitZone : public Clickable {
public:
  explicit HitZone(const juce::String& text = {}) : Clickable(text) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }
  void paintButton(juce::Graphics&, bool, bool) override {}
};

}  // namespace t3k::ui
