#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Geometry for a VST3 editor docked inside the UI. The vendor draws into a
// native child window, which ignores component clipping, transforms and
// z-order. The host works out what the user can see and which scale to ask
// of the editor.
namespace HostedEditorLayout {

// The smallest share of the UI zoom a docked editor shrinks to. Below it
// the editor keeps that scale and scrolls.
inline constexpr float kMinFit = 1.0f / 3.0f;

// The part of `target` the screen shows, in its own coordinates: inside
// every ancestor and outside anything later in z-order above it. A
// component that takes no clicks itself (an overlay layer) covers only
// through its children. Ignores whether a window exists.
juce::RectangleList<int> visibleArea(const juce::Component& target);

// The editor scale for `natural` (its size at scale 1) in `room`, both in
// desktop units: the UI zoom, shrunk to fit, never below kMinFit of it.
float fitScale(juce::Point<float> natural, juce::Point<float> room, float zoom);

}  // namespace HostedEditorLayout
