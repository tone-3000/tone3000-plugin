#include "ToneImage.h"

#include <algorithm>
#include <cmath>

#include "core/Bitmap.h"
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
// A train of fading repeats and two offset waves, in the same line weight
// as the gear glyphs. Rasterise each glyph with its title just once.
constexpr auto kDelay =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 56 40"><path d="M4 3v34 M16 9v22 M28 13v14 M40 16v8 M52 18v4" stroke="#fff" stroke-width="3" stroke-linecap="round"/></svg>)svg";
constexpr auto kFlanger =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 56 40"><path d="M2 20C10 0 20 0 28 20S46 40 54 20 M2 32C10 32 12 8 24 8S39 32 50 32H54" fill="none" stroke="#fff" stroke-width="2.5" stroke-linecap="round"/></svg>)svg";

juce::Rectangle<int> effectLabel(juce::Rectangle<int> bounds) {
  return bounds.withSizeKeepingCentre(104, 90);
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
  effectGlyph_ = nullptr;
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
  const auto& params = block.params.effectParams;
  return block.effect == ChainEffect::delay ? juce::String(juce::roundToInt(params.fxTime)) + " ms"
                                            : juce::String(params.fxRate, 2) + " Hz";
}

void ToneImage::setEffect(const ChainItem& block) {
  jassert(block.isEffect());
  const auto* glyph = block.effect == ChainEffect::delay ? kDelay : kFlanger;
  const auto value = effectReadout(block);
  if (effectGlyph_ == glyph && effectName_ == block.tone.title) {
    // Keep the cached art and glow during a time or rate drag.
    if (effectValue_ != value) {
      effectValue_ = value;
      repaint(effectValueBox(getLocalBounds()));
    }
    return;
  }
  if (url_.isNotEmpty()) setTone({}, {}, false);  // retire any artwork request from the previous block
  effectGlyph_ = glyph;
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
  if (effectGlyph_ != nullptr) {
    auto label = effectLabel(getLocalBounds());
    Icons::draw(g, effectGlyph_, label.removeFromTop(40).toFloat(), theme::kGray);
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
  if (effectGlyph_ != nullptr) {
    const auto box = effectValueBox(getLocalBounds());
    if (g.clipRegionIntersects(box))
      paint::text(g, effectValue_, box, Fonts::mono(13), theme::kMuted, juce::Justification::centred);
  }
}

}  // namespace t3k::ui
