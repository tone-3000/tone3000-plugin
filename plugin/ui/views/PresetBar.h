// Top-bar preset controls (port of PresetBar.tsx): ‹ name › pill, save and
// New and optional Scenes buttons, with anchored panels for scenes, saving and
// the preset browser (search, user section with inline rename/delete,
// TONE3000 factory section, and a reorder mode that swaps the row actions
// for a grip and drag-and-drop; rows fade out under the list's edges).
//
// Pure view over PresetStore + the active preset from ChainStore. Prev/next
// walk the list in its shown order (user section first, then factory, same
// as the native list), which is also what MIDI program-change numbers follow.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "services/Services.h"
#include "widgets/IconButton.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

class PresetBar : public juce::Component,
                  private PresetStore::Listener,
                  private ChainStore::Listener,
                  private UiPrefs::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::groupHandler(*this); }
  static constexpr int kHeight = 36;
  static constexpr int kPillWidth = 202;
  static constexpr int kSceneWidth = 72;
  static constexpr int kWidth = kPillWidth + 8 + 28 + 8 + 28;

  explicit PresetBar(Services& services);
  ~PresetBar() override;

  // Save / load leave the tuner (and load leaves any takeover) first; the
  // owner wires these so the result is visible. Defaults: plain store calls.
  std::function<void()> beforeSave;
  std::function<void()> beforeLoad;
  // New: back to the factory-default state.
  std::function<void()> onReset;

  // The browser rows' "PC n" label: font size and box width.
  static constexpr float kPcLabelPx = 11;
  static int pcLabelWidth(int pc);

  void openSavePanel();
  void openBrowsePanel();
  void closePanels();
  // False only for an unassigned slot. A failed recall shows its own error
  // and still owns the shortcut.
  bool recallScene(size_t index);

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class SavePanel;
  class ScenePanel;
  class SceneButton;
  class BrowsePanel;
  class Chevron;
  class NameButton;

  void presetsChanged(const std::vector<PresetInfo>&) override;
  void chainChanged(const ChainState&) override;
  void prefChanged(const juce::String& key) override;

  const std::optional<ActivePreset>& active() const { return services_.chain.state().preset; }
  const std::vector<PresetInfo>& presets() const { return services_.presets.presets(); }
  void step(int direction);
  void loadAndClose(const juce::String& id);
  void refreshChrome();

  Services& services_;
  std::unique_ptr<Chevron> prev_, next_;
  std::unique_ptr<NameButton> name_;
  IconButton save_{Icon::Save, 28};
  IconButton newButton_{Icon::Plus, 28};
  std::unique_ptr<SavePanel> savePanel_;
  std::unique_ptr<BrowsePanel> browsePanel_;
  std::unique_ptr<SceneButton> sceneButton_;
  std::unique_ptr<ScenePanel> scenePanel_;
};

}  // namespace t3k::ui
