#include "ToneImage.h"

#include <algorithm>
#include <cmath>

#include "core/Bitmap.h"
#include "core/EffectScale.h"
#include "core/GearGlyphs.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "model/ChainState.h"

namespace t3k::ui {

ToneImage::ToneImage(ImageLoader& loader) : loader_(loader) {
  setInterceptsMouseClicks(false, false);
  setAccessible(false);  // artwork; the tile or card carries the name
  setOpaque(true);
}

namespace {
// SVG paths on a shared 56 x 40 grid. The tile and card rasterise the
// glyph with its title once, independently of the changing value below.
const char* effectPath(ChainEffect effect) {
  switch (effect) {
    case ChainEffect::delay:
      return "M4 3v34 M16 9v22 M28 13v14 M40 16v8 M52 18v4";
    case ChainEffect::echo:
      return "M25 14A11 11 0 1 1 3 14A11 11 0 1 1 25 14Z M53 14A11 11 0 1 1 31 14A11 11 0 1 1 53 14Z "
             "M14 8v2M9 17l2 -1M19 17l-2 -1 M42 8v2M37 17l2 -1M47 17l-2 -1 M5 20L17 35H39L51 20 M22 30h12";
    case ChainEffect::reverb:
      return "M5 4H51V36H5Z M5 4L18 13H38L51 4 M5 36L18 27H38L51 36 M18 13V27 M38 13V27";
    case ChainEffect::chorus:
      return "M3 11C11 1 19 1 28 11S45 21 53 11 M3 20C11 10 19 10 28 20S45 30 53 20 "
             "M3 29C11 19 19 19 28 29S45 39 53 29";
    case ChainEffect::flanger:
      return "M2 20C10 0 20 0 28 20S46 40 54 20 M2 32C10 32 12 8 24 8S39 32 50 32H54";
    case ChainEffect::phaser:
      return "M35 20A15 15 0 1 1 5 20A15 15 0 1 1 35 20Z M51 20A15 15 0 1 1 21 20A15 15 0 1 1 51 20Z M10 20H16 "
             "M13 17v6 M40 20H46";
    case ChainEffect::tremolo:
      return "M3 14v12 M8 8v24 M13 4v32 M18 8v24 M23 14v12 M28 18v4 M33 14v12 M38 8v24 M43 4v32 M48 8v24 M53 14v12";
    case ChainEffect::rotary:
      return "M51 18C49 1 17 -2 6 16 M6 6V16H16 M5 22C7 39 39 42 50 24 M50 34V24H40 "
             "M33 20A5 5 0 1 1 23 20A5 5 0 1 1 33 20Z";
    case ChainEffect::octaver:
      return "M3 11C7 1 11 1 15.5 11S24 21 28 11S36 1 40.5 11S49 21 53 11 M3 29C11 18 20 18 28 29S45 40 53 29";
    case ChainEffect::harmonizer:
      return "M15 31A5 4 0 1 1 5 31A5 4 0 1 1 15 31V13L51 4V22A5 4 0 1 1 41 22A5 4 0 1 1 51 22 "
             "M33 8.5V26.5A5 4 0 1 1 23 26.5A5 4 0 1 1 33 26.5";
    case ChainEffect::whammy:
      return "M5 21L47 4L50 11L8 28Z M4 35H52V29H16 M21 29L27 20L34 29 M9 3V13 M4 8L9 13L14 8";
    case ChainEffect::envelope:
      return "M3 35L15 4C18 23 25 24 35 24H43L53 35 M16 35H39";
    case ChainEffect::none: break;
  }
  return nullptr;
}

juce::Rectangle<int> effectLabel(juce::Rectangle<int> bounds) {
  // Fits "Envelope Filter" with a 12 px margin on the smallest stereo tile.
  return bounds.withSizeKeepingCentre(136, 90);
}

juce::Rectangle<int> effectValueBox(juce::Rectangle<int> bounds) {
  return effectLabel(bounds).removeFromBottom(18);
}

// The stored file a URL names: its last path segment, without the query.
juce::String fileName(const juce::String& url) {
  return url.upToFirstOccurrenceOf("?", false, false).fromLastOccurrenceOf("/", false, false);
}
}  // namespace

void ToneImage::setTone(const juce::String& imageUrl, const juce::String& gear, bool local,
                        int glyphSize) {
  effectPath_ = nullptr;
  gear_ = gear;
  local_ = local;
  glyphSize_ = glyphSize;
  if (imageUrl != url_) {
    // A new URL (tone swap / model switch) gets a fresh chance to load. The
    // same picture at another address (TONE3000 serves artwork from more
    // than one host: a stored tone can name one and the API another) stays
    // up until its copy arrives.
    const bool samePicture =
        image_.isValid() && fileName(imageUrl).isNotEmpty() && fileName(imageUrl) == fileName(url_);
    url_ = imageUrl;
    if (!samePicture) image_ = {};
    if (url_.isNotEmpty())
      loader_.load(url_, ImageLoader::kArtSide, request_, [this, samePicture](const juce::Image& image) {
        if (image.isValid() || !samePicture) image_ = image;
        base_ = {};
        repaint();
      });
    else
      request_.cancel();
  }
  base_ = {};
  repaint();
}

juce::String ToneImage::effectReadout(const ChainItem& block) {
  const auto controls = effectControls(block.effect);
  if (controls.empty()) return {};
  const auto& params = block.params.effectParams;
  // The first knob is the main setting. With Sync on, the beat division
  // replaces Time. A blended harmony can have two audible intervals.
  const auto& primary = controls.front();
  if (primary.member == &EffectParams::fxTime && params.fxSync > 0)
    for (const auto& c : controls)
      if (c.member == &EffectParams::fxSync) return effectValueText(c, params.fxSync);
  const auto value = effectValueText(primary, params.*primary.member);
  if (block.effect == ChainEffect::harmonizer && params.fxBlend > 0) {
    const auto second = effectValueText(primary, params.fxSecond);
    return params.fxBlend >= 1 ? second : value + " / " + second;
  }
  return value;
}

void ToneImage::setEffect(const ChainItem& block) {
  jassert(block.isEffect());
  const auto* path = effectPath(block.effect);
  const auto value = effectReadout(block);
  if (effectPath_ == path && effectName_ == block.tone.title) {
    // Keep the cached art and glow during a knob drag.
    if (effectValue_ != value) {
      effectValue_ = value;
      repaint(effectValueBox(getLocalBounds()));
    }
    return;
  }
  if (url_.isNotEmpty()) setTone({}, {}, false);  // retire any artwork request from the previous block
  effectPath_ = path;
  effectName_ = block.tone.title;
  effectValue_ = value;
  base_ = {};
  repaint();
}

void ToneImage::setCornerRadius(float radius) {
  corner_ = radius;
  setOpaque(radius <= 0.0f);
  composited_ = {};  // the glow follows the corners
  repaint();
}

void ToneImage::setGlow(const Glow& glow) {
  if (glow == glow_) return;
  // Only the border band changes (compositeInto leaves the interior alone),
  // so dirty just that: four strips as wide as the wider of the old and new
  // falloffs, rounded out a pixel. A meter tick then repaints ~1/3 of the
  // tile instead of all of it, and everything stacked under the tile gets
  // the same smaller clip. The glow follows the rounded corners in past a
  // narrow band, so the top and bottom strips are at least a corner deep:
  // that covers the corner squares in the same four rects (every extra
  // dirty rect is its own paint pass on macOS, and costs more than the
  // pixels it saves).
  const int band = static_cast<int>(std::ceil(std::max(glow_.blur, glow.blur))) + 1;
  const int cap = std::max(band, static_cast<int>(std::ceil(corner_)));
  glow_ = glow;
  auto box = getLocalBounds();
  if (cap * 2 >= std::min(box.getWidth(), box.getHeight())) {
    repaint();
    return;
  }
  repaint(box.removeFromTop(cap));
  repaint(box.removeFromBottom(cap));
  repaint(box.removeFromLeft(band));
  repaint(box.removeFromRight(band));
}

void ToneImage::rebuildBase(float scale) {
  const int w = getWidth(), h = getHeight();
  if (w <= 0 || h <= 0) return;
  baseScale_ = scale;
  composited_ = {};
  if (image_.isValid()) {
    base_ = bitmap::cover(image_, w, h, scale);
    return;
  }
  base_ = juce::Image(juce::Image::ARGB, static_cast<int>(std::ceil(w * scale)),
                      static_cast<int>(std::ceil(h * scale)), true);
  juce::Graphics g(base_);
  g.addTransform(juce::AffineTransform::scale(scale));
  const auto box = getLocalBounds().toFloat();
  g.setColour(theme::kSurface);
  g.fillRect(box);
  if (effectPath_ != nullptr) {
    auto label = effectLabel(getLocalBounds());
    const auto glyph = label.removeFromTop(40).withSizeKeepingCentre(56, 40).toFloat();
    g.setColour(theme::kGray);
    g.strokePath(juce::Drawable::parseSVGPath(effectPath_),
                 juce::PathStrokeType(2.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded),
                 juce::AffineTransform::translation(glyph.getX(), glyph.getY()));
    label.removeFromTop(8);
    label.removeFromBottom(18);
    paint::text(g, effectName_, label, Fonts::sans(18, true), theme::kWhite,
                juce::Justification::centred);
    return;
  }
  const float size = glyphSize_ > 0 ? static_cast<float>(glyphSize_)
                                    : static_cast<float>(juce::roundToInt(box.getWidth() * 0.4f));
  // A local file has a gear when it matches a TONE3000 tone or native could
  // infer one from it (see finishLocalToneLoad); otherwise the generic file
  // glyph, never svgFor's catalog default of an amp.
  Icons::draw(g, local_ && gear_.isEmpty() ? gear::kFileIcon : gear::svgFor(gear_),
              box.withSizeKeepingCentre(size, size), theme::kGray);
}

void ToneImage::paint(juce::Graphics& g) {
  const float scale = bitmap::pixelScale(g);
  if (!base_.isValid() || !juce::approximatelyEqual(scale, baseScale_)) rebuildBase(scale);
  if (!base_.isValid()) return;
  if (corner_ > 0.0f) {
    juce::Path clip;
    clip.addRoundedRectangle(getLocalBounds().toFloat(), corner_);
    g.reduceClipRegion(clip);
  }
  // Re-blend only when the glow moved; a repaint for any other reason
  // (hover chrome, LED) reuses the last composite.
  const bool lit = glow_.alpha > 0.0f;
  if (lit && (!composited_.isValid() || compositedGlow_ != glow_)) {
    // The buffer is reused across glow ticks; only the pixels are refreshed.
    if (composited_.getBounds() != base_.getBounds())
      composited_ = juce::Image(juce::Image::ARGB, base_.getWidth(), base_.getHeight(), false);
    bitmap::copyPixels(composited_, base_);
    glow_.compositeInto(composited_, scale, corner_);
    compositedGlow_ = glow_;
  }
  bitmap::draw(g, lit ? composited_ : base_, getLocalBounds());
  if (effectPath_ != nullptr) {
    const auto box = effectValueBox(getLocalBounds());
    if (g.clipRegionIntersects(box))
      paint::text(g, effectValue_, box, Fonts::mono(13), theme::kMuted, juce::Justification::centred);
  }
}

}  // namespace t3k::ui
