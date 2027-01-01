#pragma once

#include "../../include/InputLoop.h"
#include "widgets/ChromeIconButton.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"

namespace t3k::ui {
namespace testbed { struct LoopControlsTests; }
class AudioDeviceStore;
class LoopPanel final : public Popover, private juce::Timer {
public:
  LoopPanel(InputLoop&, const AudioDeviceStore&);
  ~LoopPanel() override;
  void showButtons(bool show);
  void paint(juce::Graphics&) override;

  ChromeIconButton input, output;

private:
  friend struct testbed::LoopControlsTests;  // Exercise transfers without opening a native file chooser.

  // A held Enter must not activate both Clear and Clear now.
  struct ClearButton final : PillButton {
    using PillButton::PillButton;
    bool keyPressed(const juce::KeyPress& key) override {
      if (key.isKeyCode(juce::KeyPress::returnKey)) {
        if (held) return true;
        held = true;
      }
      return PillButton::keyPressed(key);
    }
    bool keyStateChanged(bool) override {
      if (!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::returnKey)) held = false;
      return false;
    }
    void focusLost(FocusChangeType cause) override {
      held = false;
      PillButton::focusLost(cause);
    }
    bool held = false;
  };
  InputLoop& deck_;
  const AudioDeviceStore& device_;
  PillButton primary_{"Record", PillButton::Style::filled};
  PillButton file_{"Open file", PillButton::Style::outline};
  ClearButton clear_{"Clear", PillButton::Style::outline};
  bool out_ = false, confirming_ = false, busy_ = false;
  juce::String notice_, title_, detail_;
  std::unique_ptr<juce::FileChooser> chooser_;
  std::unique_ptr<juce::ThreadPool> jobs_;
  void toggle(bool outputPanel);
  juce::String inputWarning() const;
  void act();
  void choose(bool save);
  void transfer(const juce::File&, bool save, bool outputClip);
  void timerCallback() override;
};
}
