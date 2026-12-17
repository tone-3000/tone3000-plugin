#pragma once

#include "PillButton.h"

namespace t3k::ui {
class Backend;

// The same local picker handles new inserts and matching a missing effect.
class PluginPicker final : public PillButton {
public:
  PluginPicker(Backend&, const juce::String& label);
  ~PluginPicker() override;

  std::function<void(const juce::File&)> onPick;
  void close();
  void visibilityChanged() override;

private:
  struct Menu;
  void choose(juce::File);
  std::unique_ptr<Menu> menu_;
  std::unique_ptr<juce::FileChooser> chooser_;
};
}  // namespace t3k::ui
