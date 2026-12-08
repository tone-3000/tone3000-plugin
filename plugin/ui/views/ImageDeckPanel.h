// The shared advanced panel for the stereo-image slot (port of
// ImageDeckPanel.tsx): Spread (mono chain mode) and Align (stereo chain
// mode) mount the same deck sections (native ImageDeck.h), so one panel
// serves both, keyed on the feature (which selects the parameter ids and
// help strings):
//  - Wobble knob + power: humanising drift of the delay.
//  - Crossover knob + power: lows below the cutoff skip the deck.
//  - Diffuse power: the phase-decorrelation cascade on the delayed side.
//  - PRE (Spread only): places Spread before the chain, where each side of
//    the double runs the chain on its own. Yellow while engaged.
//  - Mono-safety LED: live L/R output correlation.
// Spread's sections default on (the deck is its core sound); Align's all
// default off (purely corrective until the deck is asked for).
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "services/Services.h"
#include "widgets/ChromeTextButton.h"
#include "widgets/DimGroup.h"
#include "widgets/ParamControls.h"
#include "widgets/Popover.h"

namespace t3k::ui {

enum class ImageFeature { spread, align };
// APVTS id prefix: "spread" / "align".
juce::String imageFeaturePrefix(ImageFeature feature);

class ImageDeckPanel : public Popover, private ChainStore::Listener {
public:
  // The three sections; Spread's panel is wider by its PRE button.
  static constexpr int kWidth = 316;
  static constexpr int kHeight = 85;
  // Gap between the panel's bottom edge and its anchor's top.
  static constexpr int kGap = 6;

  ImageDeckPanel(Services& services, ImageFeature feature);
  ~ImageDeckPanel() override;

  // Restores a feature's whole deck to its defaults (Alt/Option-click on the
  // feature's Offset knob resets the feature, not just the knob).
  static void resetDeck(Backend& backend, ImageFeature feature);

  // Align on a merged rig: only the corrective delay acts before the chains
  // are summed, so the sections dim and go inert (the LED stays live).
  void setSectionsOff(bool off);

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  // A deck section: a labelled secondary knob centred in its column, its
  // power button floated beside it. The knob + label dim while off; the
  // power stays bright.
  struct Section {
    Section(Services& services, const juce::String& param, Knob::Options options,
            help::Key powerHelp);
    void layout(juce::Rectangle<int> column);
    DimGroup dim;
    ParamKnob knob;
    ParamPowerButton power;
  };
  class Led;
  // Chain routing rather than a parameter: read from and written to the
  // chain state.
  void chainChanged(const ChainState& chain) override;
  int leadWidth() const;

  Services& services_;

  // Holds every section control, at the panel's own origin.
  DimGroup sections_;
  Section wobble_, crossover_;
  ParamPowerButton diffusePower_;
  std::unique_ptr<ChromeTextButton> pre_;  // Spread only
  std::unique_ptr<Led> led_;
};

}  // namespace t3k::ui
