#pragma once

#include <juce_core/juce_core.h>

namespace t3k {

// Called off the message thread with the temporary ZIP still alive.
bool exportPresetDocument(const juce::File& source, const juce::URL& destination);

}  // namespace t3k
