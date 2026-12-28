// A draft until Apply. Profiles belong to the machine, while Input is
// still the preset's ordinary automatable gain.
#pragma once

#include "services/ParamBinding.h"
#include "services/Services.h"
#include "widgets/TextField.h"
#include "widgets/form/AlertCard.h"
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
  void updateMeasureButton();
  void measure();
  void preview(double level, const juce::String& detail = {});
  void warning(const juce::String& message, AlertVariant severity = AlertVariant::warn);
  void status(const juce::String& message, std::optional<AlertVariant> severity = {});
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
  FieldRow setup_{"Input profiles"};
  FormButton cancel_{"Cancel setup", FormButton::text(form::kBodyPx, false, theme::kLinkBlue, 0, 4)};
  SelectField options_{"Input setup or saved profile"};
  Paragraph instructions_;
  TextField dbu_, name_;
  FormBox dbuBox_{dbu_, static_cast<float>(form::fieldHeight())};
  FormBox nameBox_{name_, static_cast<float>(form::fieldHeight())};
  FormButton measure_{"Measure for 3 seconds", FormButton::outlined()};
  FormBox measureBox_{measure_, static_cast<float>(measure_.preferredHeight())};
  FormStack result_{ToggleRow::kDescriptionGap};
  Paragraph reading_{juce::String(), form::kLabelPx, theme::kWhite};
  Paragraph detail_, metadata_, feedback_;
  AlertCard warning_{AlertVariant::warn, {}};
  FormButton apply_{"Apply", FormButton::cta()};
  FormBox applyBox_{apply_, static_cast<float>(apply_.preferredHeight())};
  // The same focused button asks for and confirms deletion.
  struct DeleteButton final : FormButton {
    using FormButton::FormButton;
    bool keyPressed(const juce::KeyPress& key) override {
      if (key.isKeyCode(juce::KeyPress::returnKey)) {
        if (held) return true;
        held = true;
      }
      return FormButton::keyPressed(key);
    }
    bool keyStateChanged(bool) override {
      if (!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::returnKey)) held = false;
      return false;
    }
    void focusLost(FocusChangeType cause) override {
      held = false;
      FormButton::focusLost(cause);
    }
    bool held = false;
  };
  DeleteButton delete_{"Delete profile", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)};
  FormBox deleteBox_{delete_, static_cast<float>(delete_.preferredHeight())};
};

}  // namespace t3k::ui
