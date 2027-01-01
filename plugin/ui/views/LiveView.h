// Full editor takeover. Editing controls are absent from both the pointer
// and Tab paths in performance mode. The normal tuner opens above it.
#pragma once

#include <array>

#include "services/LiveSet.h"
#include "services/Services.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/PillButton.h"
#include "widgets/TextField.h"
#include "widgets/form/SelectField.h"

namespace t3k::ui {

class LiveView : public juce::Component, private MeterStore::Listener, private juce::FocusChangeListener, private juce::Timer {
public:
  explicit LiveView(Services&);
  ~LiveView() override;

  std::function<void()> onTuner, onClose;
  bool finishEditing();
  void stopCues() { set_.setArmed(false); }
  bool handleShortcut(const juce::KeyPress&);
  void releaseStepKeys();
  void focusTuner() { tuner_.grabKeyboardFocus(); }
  void resized() override;
  void paint(juce::Graphics&) override;
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    return a11y::groupHandler(*this);
  }

private:
  void timerCallback() override;
  void visibilityChanged() override;
  void exportTrack();
  void globalFocusChanged(juce::Component*) override;
  void meterChanged(const juce::String& id) override;
  void cpuChanged() override { updateMonitors(); }
  void updateMonitors();
  void setEditing(bool);
  void createList();
  void sync();
  void updateEditor();
  void paintEditor(juce::Graphics&, const juce::String& title) const;
  void paintCue(juce::Graphics&, juce::Rectangle<int>) const;
  void paintMonitors(juce::Graphics&) const;
  juce::String cueAction() const;
  juce::String cueStatus() const;
  juce::String cueLabel() const;
  juce::String checkLabel() const;
  void message(const juce::String&, bool warning = true);
  juce::String clockLabel() const;
  void confirmDelete(bool);

  Services& services_;
  LiveSet set_;
  using Style = PillButton::Style;
  PillButton edit_{"Edit setlists", Style::outline}, exit_{"Exit Live", Style::outline};
  PillButton previous_{"Previous", Style::outline}, next_{"Next", Style::filled}, tuner_{"Tuner", Style::outline};
  PillButton clear_{"Clear clips", Style::outline};

  a11y::AccessibleGroup editor_{"Edit setlists"};
  SelectField lists_{"Setlist"}, slots_{"Setlist position"}, presets_{"Preset to add"};
  SelectField programs_{"MIDI Program Change"};
  TextField name_, time_;
  PillButton setTime_{"Set time", Style::outline}, clearTime_{"Clear time", Style::outline};
  PillButton midi_{"Export MIDI", Style::outline}, follow_{"Start cues", Style::outline};
  std::unique_ptr<juce::FileChooser> chooser_;
  unsigned displayedReload_ = 0;
  int displayedSlot_ = -1, displayedList_ = -1, displayedTime_ = -1, second_ = -3;
  PillButton create_{"Create", Style::outline}, erase_{"Delete list", Style::outline};
  PillButton add_{"Add preset", Style::outline}, remove_{"Remove", Style::outline};
  PillButton up_{"Move up", Style::outline}, down_{"Move down", Style::outline};
  PillButton play_{"Play", Style::filled}, check_{"Check offline", Style::outline};

  juce::Rectangle<int> readout_, monitors_;
  juce::String feedback_, spoken_;
  int slot_ = 0;
  bool editing_ = false, confirming_ = false, warning_ = false;
  std::array<int, 4> heldKeys_{};
  bool inputClipped_ = false, outputClipped_ = false;
};

}  // namespace t3k::ui
