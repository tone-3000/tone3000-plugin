#include "WindowFit.h"

#include <algorithm>
#include <cmath>

#include "Design.h"

namespace t3k::ui::design {

namespace {
// A box with no size yet (before the first layout) fits at this rather
// than at zero.
constexpr double kMinScale = 0.05;

// A desktop window's hard ceiling, far beyond any display (8K is 7680 wide).
// kMaxScale caps the persisted windowed scale, not a maximized/fullscreen
// window, whose box follows the screen.
constexpr int kMaxWindowExtent = 16384;
}  // namespace

Fit fit(int boxWidth, int boxHeight, int minDesignHeight) {
  const double byWidth = boxWidth / static_cast<double>(kWidth);
  const double byHeight = boxHeight / static_cast<double>(minDesignHeight);
  if (byHeight < byWidth) {
    // Too short for the width at full scale: try giving the height back out
    // of the content column, up to kMaxSqueeze, so a maximized/fullscreen
    // 16:9 display fills the width. Past that the height picks the scale and
    // the sides go black.
    const double widthScale = std::max(kMinScale, byWidth);
    const int rows = static_cast<int>(std::floor(boxHeight / widthScale));
    const int squeeze = rows - minDesignHeight;
    if (squeeze >= -kMaxSqueeze) return {widthScale, squeeze};
    return {std::max(kMinScale, byHeight), 0};
  }
  const double scale = std::max(kMinScale, byWidth);
  // Whole design rows only, so the root never overruns the box by a
  // fraction; what is left over (under one scaled px) stays black below.
  const int rows = static_cast<int>(std::floor(boxHeight / scale));
  return {scale, std::clamp(rows - minDesignHeight, 0, kMaxStretch)};
}

void FitConstrainer::setMinDesignHeight(int designHeight) {
  minDesignHeight_ = designHeight;
  updateLimits();
}

void FitConstrainer::updateLimits() {
  setSizeLimits(kWidth, minDesignHeight_, kMaxWindowExtent, kMaxWindowExtent);
}

}  // namespace t3k::ui::design
