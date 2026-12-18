#pragma once

#include <juce_core/juce_core.h>
#include <functional>
#include <vector>

#include "InstrumentFocus.h"
#include "core/AsyncScope.h"
#include "model/Tone.h"

namespace t3k::ui {
class Services;

// Only the Advanced dialog owns one of these. No downloads or changes to
// the playing chain until the player approves a suggestion.
class SearchRig {
public:
  struct Choice {
    juce::String title, description;
    int pedalId = 0, ampId = 0;
  };
  using Done = std::function<void(juce::String)>;

  explicit SearchRig(Services& s) : services_(s) {}
  ~SearchRig() { cancel(); }
  void find(const juce::var& embedding, InstrumentFocus focus, Done done);
  const std::vector<Choice>& choices() const { return choices_; }
  void apply(int index, Done done);
  void cancel();

  static std::vector<Choice> suggest(std::vector<Tone> pedals, std::vector<Tone> amps, InstrumentFocus focus);

private:
  Services& services_;
  AsyncScope scope_;
  std::vector<Choice> choices_;
  bool loading_ = false;
};
}  // namespace t3k::ui
