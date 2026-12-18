#pragma once

#include "../../include/InputLoop.h"
#include "widgets/ChromeIconButton.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"

namespace t3k::ui {
class LoopPanel final : public Popover, private juce::Timer {
public:
  explicit LoopPanel(InputLoop&);
  ~LoopPanel() override;
  void showButtons(bool show);
  void paint(juce::Graphics&) override;

  ChromeIconButton input, output;

private:
  InputLoop& deck_;
  PillButton primary_{"Record", PillButton::Style::filled};
  PillButton file_{"Open file", PillButton::Style::outline};
  PillButton clear_{"Clear", PillButton::Style::outline};
  bool out_ = false, confirming_ = false, busy_ = false;
  juce::String notice_, title_, detail_;
  std::unique_ptr<juce::FileChooser> chooser_;
  std::unique_ptr<juce::ThreadPool> jobs_;
  void toggle(bool outputPanel);
  void act();
  void choose(bool save);
  void transfer(const juce::File&, bool save, bool outputClip);
  void timerCallback() override;
};
}
