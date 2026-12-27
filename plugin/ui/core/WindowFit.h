// How a window box holds the design, shared by the plugin editor and the
// testbed host so both fit the root the same way.
//
// The width picks the scale: the root is always kWidth design px wide, so
// `scale = width / kWidth`. The height is free above the aspect-locked
// minimum (the design box at that scale): the surplus, in design px, is the
// column's stretch (PluginRoot::setStretch), and the window fills top to
// bottom at every aspect from the plugin's own 1024:578 up to an iPad's 4:3.
// A box modestly shorter than the aspect-locked minimum (a maximized or
// fullscreen 16:9 display, whose chrome eats a little height) gives up that
// room from the content column instead and still fills the width. Past
// kMaxSqueeze, or when the width itself cannot fit, it scales by height and
// letterboxes horizontally, so the UI is never squished or clipped.
//
// FitConstrainer is the matching resize policy for a desktop window. It
// holds the design box as the minimum (1x wide, whole design tall) and
// leaves the height free above that minimum at any width: maximize and
// fullscreen hand us a wide, short box, which fit() squeezes or letterboxes
// instead of scaling or clipping. The maximum is only a sanity ceiling well
// past any display (8K/16K), so window managers can maximize or fullscreen
// on large monitors instead of being clamped to the 2x persisted-scale range.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace t3k::ui::design {

struct Fit {
  double scale = 1.0;  // uniform; what the root's transform and Services::zoom carry
  int stretch = 0;     // design px added to (or, below zero, taken from) the content column
};

// `minDesignHeight` is the design box at the current chrome (kHeight plus
// the strips). The scale never drops below a floor, so a box with no size
// yet is harmless.
Fit fit(int boxWidth, int boxHeight, int minDesignHeight);

class FitConstrainer : public juce::ComponentBoundsConstrainer {
public:
  // The design box's minimum height; re-set whenever the chrome changes.
  void setMinDesignHeight(int designHeight);
  int minDesignHeight() const { return minDesignHeight_; }

  // Publish the current min/max limits. Called when the chrome changes and
  // by hosts that read static limits rather than asking (VST3, CLAP).
  void updateLimits();

private:
  int minDesignHeight_ = 0;
};

}  // namespace t3k::ui::design
