// The search box's two parts for a search by audio (Select Tone mockups,
// "Search by Audio"):
//
// - AudioButton: the [↑ Audio] pill at the right end of the search box,
//   which opens the Search by Audio modal. It shows while the box holds no
//   typed text (the box holds text or a clip, never both).
// - AudioSearchField: the box itself while a search by audio is in force.
//   In place of the text input it carries a chip naming the clip, with an
//   × that leaves the search; after a failed request the chip turns red and
//   reads "Search failed. Try Again".
//
// Both are laid out in screen pixels, like the rest of the browser's body.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "widgets/Clickable.h"
#include "widgets/HitZone.h"

namespace t3k::ui {

class AudioButton : public Clickable {
public:
  static constexpr int kHeight = 28;
  // Its gap from the search box's right edge.
  static constexpr int kInset = 6;

  AudioButton();
  void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
};

class AudioSearchField : public juce::Component {
public:
  enum class State { ready, failed };

  AudioSearchField();

  void setClip(const juce::String& name, State state);
  // Room kept clear at the right end for the Audio button.
  void setTrailingInset(int px);

  // The chip's ×: leave the search by audio.
  std::function<void()> onRemove;
  // The failed chip's Try Again.
  std::function<void()> onRetry;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  void layoutChip();

  juce::String name_;
  State state_ = State::ready;
  int trailingInset_ = 0;
  juce::Rectangle<int> chip_, iconBox_, textBox_;
  juce::String shownName_;
  HitZone remove_, retry_;
};

}  // namespace t3k::ui
