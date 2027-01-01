#pragma once

#include <juce_core/juce_core.h>

namespace t3k::expression {

// This order also defines the host parameter order. Append only.
inline constexpr int kPositions = 12;
enum Control { input, mix, output, count };
inline constexpr const char* kSuffix[] = {"Input", "Mix", "Output"};
inline constexpr const char* kLabel[] = {"In", "Mix", "Out"};

inline juce::String id(bool right, int index, Control control) {
  return (right ? "rightBlock" : "block") + juce::String(index + 1) + kSuffix[control];
}

inline juce::String name(bool right, int index, Control control) {
  return (right ? "R Block " : "Block ") + juce::String(index + 1) + " " + kLabel[control];
}

}  // namespace t3k::expression
