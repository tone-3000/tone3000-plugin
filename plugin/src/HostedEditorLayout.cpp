#include "HostedEditorLayout.h"

#include <algorithm>

namespace HostedEditorLayout {

namespace {
void subtractCover(const juce::Component& target, const juce::Component& cover, juce::RectangleList<int>& area) {
  if (area.isEmpty() || !cover.isVisible() || cover.getAlpha() <= 0.0f) return;
  bool self = false, children = false;
  cover.getInterceptsMouseClicks(self, children);
  // A toast paints its own bounds but passes all pointer events through.
  // A transparent overlay container only covers through its children.
  if (self || !children) {
    area.subtract(target.getLocalArea(&cover, cover.getLocalBounds()));
    return;
  }
  for (const auto* child : cover.getChildren()) subtractCover(target, *child, area);
}
}  // namespace

juce::RectangleList<int> visibleArea(const juce::Component& target) {
  if (!target.isVisible()) return {};
  juce::RectangleList<int> area(target.getLocalBounds());
  const juce::Component* child = &target;
  for (const auto* parent = target.getParentComponent(); parent != nullptr && !area.isEmpty();
       child = parent, parent = parent->getParentComponent()) {
    if (!parent->isVisible()) return {};
    area.clipTo(target.getLocalArea(parent, parent->getLocalBounds()));
    for (int i = parent->getIndexOfChildComponent(child) + 1; i < parent->getNumChildComponents(); ++i)
      subtractCover(target, *parent->getChildComponent(i), area);
  }
  return area;
}

float fitScale(juce::Point<float> natural, juce::Point<float> room, float zoom) {
  if (!(zoom > 0.0f)) zoom = 1.0f;
  if (!(natural.x > 0.0f) || !(natural.y > 0.0f)) return zoom;
  const float fit = std::min({zoom, room.x / natural.x, room.y / natural.y});
  return std::max(fit, zoom * kMinFit);
}

}  // namespace HostedEditorLayout
