// Scroll-wheel units. The web UI tuned its wheel gestures in CSS pixels of
// WheelEvent.deltaY (useHorizontalWheelScroll.ts); JUCE reports deltas in
// abstract "pages" instead. A precise trackpad delta is pixels × 0.5 / 256.
// A notched click depends on the platform: 120 × 0.5 / 256 = 0.234375 on
// Windows (one WHEEL_DELTA), 50 / 256 on X11, and around 0.04 on macOS
// (10 / 256 per line, before the OS's acceleration). One conversion keeps
// the web's per-pixel constants meaningful.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace t3k::ui::wheel {

inline constexpr float kPixelsPerUnit = 512.0f;

// One notched wheel step on Windows, in those pixels: WHEEL_DELTA (120)
// through JUCE's 0.5/256 page scaling is 0.234375 pages, i.e. 120px here.
// Per-control rates divide by this. An X11 click is a little under one notch
// (100px) and a slow macOS click a sixth of one (20px), so those take more
// clicks. Written as its derivation rather than a literal 120 so the source
// is obvious.
inline constexpr float kNotchPixels = 0.5f * 120.0f / 256.0f * kPixelsPerUnit;

// WheelEvent.deltaY: positive scrolls the content down; JUCE's sign is the
// opposite. Both already follow the OS's natural-scrolling setting.
inline float pixelsY(const juce::MouseWheelDetails& w) { return -w.deltaY * kPixelsPerUnit; }

}  // namespace t3k::ui::wheel
