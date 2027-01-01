// Optional, local preprocessing for Search by Audio. This estimates which
// parts of a mix belong to an instrument. Overlapping sources can bleed.
#pragma once

#include <vector>

namespace t3k::ui {

enum class InstrumentFocus { fullMix, guitar, bass };

// Work on the clip loader's thread, after conversion to 48 kHz. Replace
// the mono fold with the estimate, using the stereo difference (L-R)/2
// when available. Pass an empty side for mono or multichannel recordings.
// Returns false if the loader cancelled the job. The input then stays intact.
bool applyInstrumentFocus(std::vector<float>& mono, const std::vector<float>& side, InstrumentFocus focus);

}  // namespace t3k::ui
