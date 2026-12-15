// A draft until Apply. Profiles belong to the machine, while Input is
// still the preset's ordinary automatable gain.
#pragma once

#include "services/ParamBinding.h"
#include "services/Services.h"
#include "widgets/TextField.h"
#include "widgets/form/FormRows.h"
#include "widgets/form/SelectField.h"

namespace t3k::ui {

class InputProfiles : public FormStack, private UiClock::Listener, private AudioDeviceStore::Listener {
public:
  explicit InputProfiles(Services& services);
  ~InputProfiles() override;

  std::function<void(float)> onCalibration;
  void chainChanged();

private:
  void audioDeviceChanged() override { chainChanged(); }
  void tick() override;
  void stop();
  void open(bool show);
  void choose(const juce::String& choice);
  void measure();
  void preview(double level, const juce::String& detail = {});
  void feedback(const juce::String& message);
  void status(const juce::String& message);
  void apply();
  void remove();
  void load();
  bool store(const juce::Array<juce::var>& updated);
  juce::String source() const;

  Services& services_;
  ParamBinding input_;
  juce::String snapshot_, source_, method_;
  juce::Array<juce::var> profiles_;
  int selected_ = -1;
  bool listening_ = false, confirming_ = false, writable_ = false;
  juce::uint32 started_ = 0;
  double reference_ = 0;
  std::optional<double> level_;

  FormButton toggle_{"Input profiles", FormButton::outlined()};
  FormBox toggleBox_{toggle_, static_cast<float>(toggle_.preferredHeight())};
  SelectField options_{"Input setup or saved profile"};
  Paragraph instructions_, feedback_, metadata_;
  TextField dbu_, name_;
  FormBox dbuBox_{dbu_, static_cast<float>(form::fieldHeight())};
  FormBox nameBox_{name_, static_cast<float>(form::fieldHeight())};
  FormButton measure_{"Measure for 3 seconds", FormButton::outlined()};
  FormBox measureBox_{measure_, static_cast<float>(measure_.preferredHeight())};
  FormButton apply_{"Apply", FormButton::cta()};
  FormBox applyBox_{apply_, static_cast<float>(apply_.preferredHeight())};
  FormButton delete_{"Delete profile", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)};
  FormBox deleteBox_{delete_, static_cast<float>(delete_.preferredHeight())};
};

}  // namespace t3k::ui
