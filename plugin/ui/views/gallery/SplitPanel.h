// The branch's frequency split (see setChainSplit in Processor.h and the
// split section of plugin/docs/chain-merge-spec.md), in two pieces:
//
//  - SplitButton: the crossover glyph on the branch point, where the rails
//    part for the two chains. Filled while the split is on; a click opens
//    the panel. Its accessible description says what the split does now.
//  - SplitPanel: the popover it opens, laid out like the image decks:
//      [power] [response] [Frequency knob] [Slope 12|24|48]
//    The power turns the split on (crossover) or off (full band): chain
//    routing, one undo step. Frequency and slope are host parameters
//    (splitFrequency, splitSlope), bound like any knob. The response draws
//    both bands' magnitude on a log axis: the low band (Left chain), the high
//    band (Right chain) and their flat sum. While the split is off the
//    controls behind the power dim and go inert, like a deck section's.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "core/Theme.h"
#include "services/Services.h"
#include "widgets/ChromeIconButton.h"
#include "widgets/DimGroup.h"
#include "widgets/ParamControls.h"
#include "widgets/Popover.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

namespace split {
// The slopes the splitSlope parameter offers, by choice index.
inline constexpr int kSlopeDb[] = {12, 24, 48};
inline constexpr int kNumSlopes = 3;
inline constexpr double kDefaultHz = 250.0;
// The choice index a parameter's normalised value lands on.
int slopeIndex(float normalised);
// Magnitude (linear) of one band at `hz` for a split at `crossoverHz`: a
// Linkwitz-Riley band of the slope's order, 1 / (1 + w^2N) low and
// w^2N / (1 + w^2N) high (w = hz / crossoverHz; N = 1, 2, 4). The two add
// up to 1 at every frequency, and each is ½ (-6 dB) at the crossover. The
// same prototype the processor's SplitCrossover::lowMagnitude documents.
double bandGain(double hz, double crossoverHz, int slope, bool high);
// What the split does, in words, for screen readers and the button's
// description.
juce::String describe(bool crossover, double crossoverHz, int slope);
}  // namespace split

class SplitButton : public ChromeIconButton {
public:
  explicit SplitButton(Services& services);
  void paintButton(juce::Graphics&, bool, bool) override;

  // The branch splits into bands (the crossover) or not.
  void setCrossover(bool crossover);
  bool crossover() const { return crossover_; }

private:
  void describeState();

  ParamBinding frequency_, slope_;
  bool crossover_ = false;
};

class SplitPanel : public Popover, private ChainStore::Listener {
public:
  static constexpr int kPadTop = 14, kPadSide = 16, kPadBottom = 8;
  static constexpr int kLeadGap = 12;
  static constexpr int kResponseWidth = 176;
  static constexpr int kSectionWidth = 82;
  static constexpr int kSectionGap = 18;
  static constexpr int kWidth = 2 * kBorder + 2 * kPadSide + theme::kIconBoxSize + kLeadGap + kResponseWidth +
                                2 * (kSectionGap + kSectionWidth);
  static constexpr int kHeight = 85;
  // Gap between the panel and its anchor (the split button).
  static constexpr int kGap = 8;

  explicit SplitPanel(Services& services);
  ~SplitPanel() override;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class Response;
  void chainChanged(const ChainState& chain) override;
  void sync();

  Services& services_;
  ChromeIconButton power_;
  // The controls the power gates (dimmed while the split is off).
  DimGroup sections_;
  std::unique_ptr<Response> response_;
  ParamKnob frequency_;
  SegmentedText slope_;
  ParamBinding slopeBinding_;
};

}  // namespace t3k::ui
