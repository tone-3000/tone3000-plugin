#include "PlayButton.h"

#include <cmath>

#include "core/Theme.h"

namespace t3k::ui {

PlayButton::PlayButton() {
  setSize(kSize, kSize);
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void PlayButton::setMode(Mode mode) {
  if (mode == mode_) return;
  mode_ = mode;
  syncTimer();
  repaint();
}

void PlayButton::syncTimer() {
  if (mode_ == Mode::loading && isShowing()) startTimerHz(60);
  else stopTimer();
}

void PlayButton::paintButton(juce::Graphics& g, bool, bool down) {
  const auto box = getLocalBounds().toFloat();
  const float alpha = (isEnabled() ? 1.0f : theme::kDisabledOpacity) * (down ? 0.7f : 1.0f);
  g.setColour(theme::kWhite.withMultipliedAlpha(alpha));
  g.fillEllipse(box);

  const auto centre = box.getCentre();
  g.setColour(theme::kBlack);
  switch (mode_) {
    case Mode::play: {
      // Nudged right: a triangle's visual centre sits left of its box's.
      const auto glyph = juce::Rectangle<float>(kGlyph - 3, kGlyph - 2).withCentre(centre.translated(1.0f, 0));
      juce::Path triangle;
      triangle.addTriangle(glyph.getTopLeft(), glyph.getBottomLeft(), {glyph.getRight(), glyph.getCentreY()});
      triangle.closeSubPath();
      // Filled, and stroked for the rounded corners.
      g.fillPath(triangle);
      g.strokePath(triangle, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
      break;
    }
    case Mode::stop:
      g.fillRoundedRectangle(juce::Rectangle<float>(kGlyph - 2, kGlyph - 2).withCentre(centre), 2.0f);
      break;
    case Mode::loading: {
      const auto ring = juce::Rectangle<float>(kSpinner, kSpinner).withCentre(centre);
      g.setColour(theme::kBlack.withAlpha(0.2f));
      g.drawEllipse(ring, kSpinnerStroke);
      const double turn = std::fmod(juce::Time::getMillisecondCounterHiRes() / 1000.0, kTurnSeconds) / kTurnSeconds;
      const float start = static_cast<float>(turn * juce::MathConstants<double>::twoPi);
      juce::Path arc;
      arc.addCentredArc(centre.x, centre.y, kSpinner / 2, kSpinner / 2, 0, start, start + juce::MathConstants<float>::halfPi, true);
      g.setColour(theme::kBlack);
      g.strokePath(arc, juce::PathStrokeType(kSpinnerStroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
      break;
    }
  }
}

}  // namespace t3k::ui
