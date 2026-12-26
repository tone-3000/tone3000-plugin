#pragma once

#include "../../include/EqMatchCapture.h"
#include "Result.h"
#include "model/ChainState.h"

namespace t3k::ui::match {

// Average power, independent of recording level, on the editor's log axis.
using Spectrum = std::array<double, 64>;
struct Options {
  double amount = 0.6;
  double smoothingOctaves = 2.0 / 3.0;
  double limitDb = 6;
  bool protectBass = true;
};

// Decode and transform on the worker, never on the audio thread.
Result<Spectrum> reference(const juce::URL& url);
Result<Spectrum> analyse(const juce::AudioBuffer<float>& input, double rate);

// Small, deterministic fit for the message thread. Deltas refer to A, never
// to the last preview, so repeated adjustments cannot accumulate.
Result<EqMatchCapture::Changes> fit(const Spectrum& target, const Spectrum& source,
                                    const std::vector<EqBand>& bands, double rate, Options options);

}  // namespace t3k::ui::match
