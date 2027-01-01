#include "PluginPicker.h"

#include "../../include/PluginFormats.h"

#include "DragScroller.h"
#include "MenuRow.h"
#include "Popover.h"
#include "backend/Backend.h"
#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {
struct PluginPicker::Menu final : Popover {
  Menu(PluginPicker& picker, const juce::Array<juce::File>& files) {
    constexpr int width = 264, inset = 8, heading = 30;
    auto addRow = [&](juce::String label, juce::File file) {
      auto row = std::make_unique<MenuRow>(label, std::nullopt);
      row->setTitle(label);
      row->setHelpText(file == juce::File() ? "Select a local audio plug-in file or bundle."
                                            : "Load this " + plugin_formats::label(file) + " from " + file.getFullPathName());
      row->onClick = [this, &picker, file] {
        if (!isOpen()) return;
        close();
        picker.choose(file);
      };
      row->setBounds(0, static_cast<int>(rows.size()) * MenuRow::kHeight, width, MenuRow::kHeight);
      content.addAndMakeVisible(*row);
      rows.push_back(std::move(row));
    };
    for (const auto& file : files)
      addRow(file.getFileNameWithoutExtension() + "  (" + plugin_formats::label(file) + ")", file);
    addRow("Browse for plug-in...", {});
    content.setSize(width, rows.back()->getBottom());
    viewport.setViewedComponent(&content, false);
    viewport.setBounds(inset, inset + heading, width, std::min(content.getHeight(), MenuRow::kHeight * 7));
    addAndMakeVisible(viewport);
    setSize(width + 2 * inset, viewport.getBottom() + inset);
  }

  void paint(juce::Graphics& g) override {
    auto box = getLocalBounds().toFloat();
    paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
    paint::border(g, box, theme::kPanelCorner, theme::kBorder);
    paint::text(g, "INSTALLED EFFECTS", {20, 8, getWidth() - 40, 30}, Fonts::mono(12), theme::kMuted);
  }

  std::vector<std::unique_ptr<MenuRow>> rows;
  juce::Component content;
  DragScroller viewport{DragScroller::Axis::vertical, DragScroller::Keys::none};
};

PluginPicker::PluginPicker(Backend& backend, const juce::String& label) : PillButton(label, Style::outline) {
  setComponentID("hostPlugins");
  setTitle(label);
  setHelpText("Choose a trusted audio effect. It runs inside TONE3000 and can reopen with this rig.");
  onClick = [this, &backend] {
    if (menu_ && menu_->isOpen()) return close();
    menu_ = std::make_unique<Menu>(*this, backend.installedPlugins());
    menu_->open(*this, Popover::Align::right, 8);
  };
}

PluginPicker::~PluginPicker() { close(); }
void PluginPicker::close() { if (menu_) menu_->close(); }
void PluginPicker::visibilityChanged() { if (!isVisible()) close(); }

void PluginPicker::choose(juce::File file) {
  // A successful pick closes the browser and destroys this button.
  const juce::Component::SafePointer<PluginPicker> self(this);
  juce::MessageManager::callAsync([self, file] {
    if (!self || !self->isShowing() || !self->isEnabled()) return;
    if (file != juce::File()) {
      if (auto pick = self->onPick) pick(file);
      return;
    }
    juce::String filter = "*.vst3;*.lv2";
    if (plugin_formats::supported("AU")) filter += ";*.component";
    if (plugin_formats::supported("LADSPA")) filter += ";*.so";
    // Windows' native folder picker cannot also select single-file effects.
    self->chooser_ = std::make_unique<juce::FileChooser>("Choose a trusted audio effect", juce::File(), filter, false);
    self->chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                                    juce::FileBrowserComponent::canSelectDirectories,
        [self](const juce::FileChooser& chooser) {
          if (!self || chooser.getResult() == juce::File()) return;
          self->choose(chooser.getResult());
        });
  });
}
}  // namespace t3k::ui
