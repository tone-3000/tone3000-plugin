// Two-up tone card in the browser grid (the web's row card): square artwork
// on the left with the play button in its bottom-left corner; gear +
// format, title, creator and counts stacked beside it, centred against the
// image.
// Disabled cards (NAM tones with no A2 model, or any card while another
// pick resolves) dim and refuse the click; the card being picked carries
// the busy overlay instead.
//
// The play button auditions the tone (ToneAudition): it spins while the
// tone loads and turns to stop while it plays, and the card's edge carries
// the gallery tiles' live energy glow, off the auditioning block's output
// meter. Clicking the card itself chooses the tone, as ever.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

#include "core/TextFlow.h"
#include "model/Tone.h"
#include "services/ImageLoader.h"
#include "services/ToneAudition.h"
#include "widgets/Avatar.h"
#include "widgets/BusyOverlay.h"
#include "widgets/Clickable.h"
#include "widgets/FormatBadge.h"
#include "widgets/PlayButton.h"
#include "widgets/ToneImage.h"
#include "widgets/Accessible.h"
#include "widgets/ContextMenu.h"
#include "widgets/EnergyGlow.h"

namespace t3k::ui {

class ToneCard : public Clickable, public a11y::ContextMenuTarget {
public:
  static constexpr int kPad = 12;
  static constexpr int kImage = 112;
  static constexpr float kCorner = 12;
  static constexpr int kStatIcon = 14;
  static constexpr int kStatGap = 6;
  static constexpr int kStatIconWidth = kStatIcon + kStatGap;

  ToneCard(ImageLoader& images, MeterStore& meters, const Tone& tone);
  ~ToneCard() override;

  const Tone& tone() const { return tone_; }
  std::function<void(const juce::String&)> onOpenUrl;
  // The play button: audition this tone, or stop it.
  std::function<void()> onPlay;
  // `blockId`: the block playing it ("" while none does), whose output
  // level the card's edge glows with.
  void setAudition(ToneAudition::Status status, const std::string& blockId);
  // NAM tones without an A2 model: the plugin can't load them.
  static bool unavailable(const Tone& tone) { return tone.isNam() && tone.a2ModelsCount == 0; }

  // Natural height at `width` (padding included): the image, or a taller
  // text column, fractional like the grid row it sizes.
  float contentHeightFor(int width);
  // The grid row's (fractional) height this card is stretched to; its
  // bounds are that snapped to the pixel grid.
  void setContentHeight(float height);
  void setLoading(bool loading);
  void setDisabled(bool disabled);
  bool canSelect() const { return !disabled_; }
  // Keyboard / screen reader only (Shift+F10, the Applications key, the
  // showMenu action on a focused card): "Open on web". A right-click does
  // nothing here, as before.
  void openMenu(juce::Point<int> point);
  void keyboardContextMenu() override;
  juce::String spokenKeys() const override;

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
  void resized() override;

private:
  juce::String webUrl() const;
  std::unique_ptr<ContextMenu> menu_;
  static constexpr int kGapX = 16;
  static constexpr int kPlayInset = 8;  // the play button from the artwork's corner
  static constexpr float kImageCorner = 8;
  static constexpr int kRowGap = 8;
  static constexpr float kTitlePx = 14;
  static constexpr float kTitleLine = kTitlePx * 1.3f;
  static constexpr int kTitleLines = 2;
  static constexpr float kBodyPx = 13;
  static constexpr int kGearGap = 10;
  static constexpr int kStatsGap = 16;
  static constexpr int kAvatar = 22;
  static constexpr int kCreatorGap = 8;

  // The text column's width in a card `width` wide.
  static float columnWidthFor(int width) {
    return static_cast<float>(width - 2 * kPad - kImage - kGapX);
  }
  // Wrap the title and total the text column for `width`.
  void measure(int width);
  void syncState();
  void paintSurface(juce::Graphics& g);

  Tone tone_;
  MeterStore& meters_;
  std::string auditionBlockId_;
  std::unique_ptr<EnergyGlow> glow_;  // while a block plays the tone
  juce::Image surface_;               // the surface with the glow blended in
  Glow surfaceGlow_;
  bool loading_ = false;
  bool disabled_ = false;
  ToneAudition::Status audition_ = ToneAudition::Status::off;

  ToneImage image_;
  FormatBadge badge_;
  Avatar avatar_;
  PlayButton play_;
  std::unique_ptr<BusyOverlay> busy_;

  // Text column measured at the last width; rows placed by resized() (card
  // coordinates, fractional like the browser's centred flex column).
  int builtWidth_ = -1;
  std::unique_ptr<TextFlow> title_;
  float columnHeight_ = 0;
  float contentHeight_ = 0;
  juce::Rectangle<float> titleBox_, gearRow_, statsRow_, creatorRow_;
};

}  // namespace t3k::ui
