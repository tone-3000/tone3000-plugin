#pragma once

#include <array>
#include <memory>

#include "model/ChainState.h"
#include "services/Services.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/ChromeTextButton.h"
#include "widgets/Knob.h"

namespace t3k::ui {

// Two rows inside the normal block card. The card places its existing
// model picker over the A slot, so stepping and search work here too.
class CabMixerView : public a11y::AccessibleGroup {
public:
  CabMixerView(Services& services, const std::string& blockId);
  void sync(const ChainItem& block, bool spread);
  static juce::Rectangle<int> pickerBounds();
  void resized() override;
  void paint(juce::Graphics& g) override;

private:
  struct Strip : a11y::AccessibleGroup {
    Strip() : a11y::AccessibleGroup("IR") {}
    std::array<std::unique_ptr<Knob>, CabSettings::invert> knobs;
    ChromeTextButton invert{"INV", help::Key::cabInvert};
  };
  void edit(const char* control, float value);

  Services& services_;
  const std::string blockId_;
  Strip rows_[2];
  Knob blend_;
  ChromeTextButton load_{"LOAD WAV", help::Key::cabLoad};
  ChromeTextButton copy_{"COPY A", help::Key::cabCopy};
  ChromeTextButton clear_{"CLEAR", help::Key::cabClear};
  CabSettings settings_;
  juce::String nameA_, nameB_;
  bool active_ = false, loading_ = false, failed_ = false, panActive_ = false;
};

}  // namespace t3k::ui
