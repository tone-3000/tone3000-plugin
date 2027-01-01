#pragma once

#include "Popover.h"
#include "TextField.h"
#include "core/DelayedCall.h"
#include "form/FormControls.h"
#include "services/MidiMapStore.h"

namespace t3k::ui {

// One panel per editor. Its opener may disappear during a mapping update
// (Settings rebuilds its rows and the chain can change while learning).
class MidiExpressionPanel final : public Popover, private MidiMapStore::Listener {
public:
  explicit MidiExpressionPanel(MidiMapStore& store);
  ~MidiExpressionPanel() override;

  bool available(const juce::String& target) const;
  bool showFor(juce::Component& anchor, const juce::String& target,
               std::function<void()> groupAction = {});
  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  void midiMapChanged() override;
  void sync();
  void stopListening();
  void apply();
  void status(juce::String message, bool highlight);

  MidiMapStore& store_;
  juce::String target_, title_, message_;
  bool highlight_ = false, listening_ = false;
  DelayedCall timeout_;
  TextField cc_, start_, end_;
  FormButton learn_{"MIDI Learn", FormButton::outlined()};
  FormButton reverse_{"Reverse", FormButton::outlined()};
  FormButton apply_{"Apply", FormButton::cta()};
  FormButton remove_{"Remove", FormButton::text(13, false, juce::Colours::white)};
  FormButton group_{"Open controls", FormButton::outlined()};
};

class MidiExpressionHost {
public:
  virtual ~MidiExpressionHost() = default;
  virtual MidiExpressionPanel& expressionPanel() = 0;
};

}  // namespace t3k::ui
