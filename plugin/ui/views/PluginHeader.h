// Full-width top bar (port of PluginHeader.tsx): logo, preset controls,
// stereo toggle, tuner, undo/redo and the account menu.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "AccountMenu.h"
#include "PresetBar.h"
#include "StereoModeToggle.h"
#include "core/Design.h"
#include "services/ParamBinding.h"
#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

class PluginHeader : public juce::Component, private ChainStore::Listener, private ToneSession::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::ignoredHandler(*this); }
  static constexpr int kHeight = design::kHeaderHeight;

  explicit PluginHeader(Services& services);
  ~PluginHeader() override;

  PresetBar& presetBar() { return presetBar_; }

  void setTunerShown(bool shown);
  void setMetronomeShown(bool shown);
  void focusTunerButton() { if (tuner_.isShowing()) tuner_.grabKeyboardFocus(); }
  void focusMetronomeButton() { if (metronome_.isShowing()) metronome_.grabKeyboardFocus(); }
  void focusAccount() { if (account_.isShowing()) account_.grabKeyboardFocus(); }

  std::function<void(bool show)> onToggleTuner, onToggleMetronome;
  std::function<void(bool stereo)> onStereoToggle;
  std::function<void()> onUndo, onRedo, onOpenSettings, onLogin, onLogout;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class LogoLink;

  void chainChanged(const ChainState& state) override;
  // Signed in / out, or the identity refreshed: the account pill's menu
  // and avatar follow the session.
  void sessionChanged() override;
  void syncMetronomeButton();

  Services& services_;
  juce::String avatarUrl_;
  std::unique_ptr<LogoLink> logo_;
  PresetBar presetBar_;
  StereoModeToggle stereo_;
  IconButton tuner_;
  IconButton metronome_;
  ParamBinding metronomeRunning_;
  IconButton undo_{Icon::Undo2, 28};
  IconButton redo_{Icon::Redo2, 28};
  AccountMenu account_;
  // Mono/stereo, tuner, metronome, undo/redo and account: one group for
  // screen readers and the group keys, the preset bar being another.
  a11y::AccessibleGroup tools_{"Toolbar", true};
  bool tunerShown_ = false, metronomeShown_ = false;
};

}  // namespace t3k::ui
