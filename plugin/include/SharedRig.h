#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <functional>
#include <vector>

// The transferable recipe contains no serialized JUCE trees, model bytes,
// filenames or URLs. A fresh snapshot is built only from the fields below.
namespace t3k::rigs {

inline constexpr int maxBytes = 32 * 1024;
inline constexpr int maxBlocks = 16;

// The view owns the request. The single download worker locks its weak
// handle only to register the current stream, never during blocking I/O.
// Thus the final release on cancel interrupts the read even during connect.
struct Request {
  ~Request() {
    if (interrupt) interrupt();
  }
  std::function<void()> interrupt;
};

struct Credits {
  juce::String name, creator, style;
};

struct Recipe {
  Credits credits;
  juce::String text;
  juce::ValueTree preset;
  std::vector<juce::ValueTree> blocks;  // nodes in preset, in signal order

  bool stereo() const { return preset.getChildWithName("ChainSnapshot")["stereoEnabled"]; }
  bool matches(const juce::String& search, const juce::String& filter) const;
};

// V1 records these controls by name in normalized units. A change to this
// list requires a corresponding recipe version or migration.
const std::vector<juce::String>& parameterIds();
bool validHandle(const juce::String& handle);
bool officialDownload(const juce::String& url, int modelId);
juce::Result parse(const juce::String& text, Recipe& recipe);
juce::Result encode(const Credits& credits, const juce::ValueTree& snapshot,
                    const std::vector<float>& normalized, Recipe& recipe);

}  // namespace t3k::rigs
