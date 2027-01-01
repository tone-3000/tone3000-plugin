// The Dynamic Amp page of a NAM card. Capture edits are a draft until
// explicitly applied. Once loaded, the processor owns the measured ranges.
#pragma once

#include <memory>
#include <vector>

#include "core/AsyncScope.h"
#include "services/Services.h"
#include "widgets/PillButton.h"
#include "widgets/form/SelectField.h"

namespace t3k::ui {

class DynamicAmpView : public juce::Component {
public:
  DynamicAmpView(Services& services, const ChainItem& block, std::vector<Model> models);
  ~DynamicAmpView() override;

  void sync(const DynamicAmpState& state, bool available, const std::vector<Model>& catalog);
  void focusContent();
  void resized() override;
  void paint(juce::Graphics& g) override;

private:
  class Setup;
  struct Dial;
  void beginEdit();
  void apply();
  void updateView();
  void syncDials();
  void updateFeedback();

  Services& services_;
  const std::string blockId_;
  const int activeId_;
  const bool local_;
  const juce::String title_;
  std::vector<Model> models_;
  DynamicAmpState state_;
  bool available_ = false, editing_ = false, authorizing_ = false, applying_ = false, focusOnLoad_ = false;
  juce::String error_, positionLabel_, checkLabel_;
  SelectField channel_{"Channel"};
  PillButton edit_{"Edit captures", PillButton::Style::outline};
  PillButton retry_{"Retry", PillButton::Style::filled};
  PillButton off_{"Turn off", PillButton::Style::outline};
  PillButton apply_{"Enable", PillButton::Style::filled};
  PillButton cancel_{"Cancel", PillButton::Style::outline};
  std::unique_ptr<Setup> setup_;
  std::vector<std::unique_ptr<Dial>> dials_;
  AsyncScope authScope_;
};

}  // namespace t3k::ui
