#pragma once

#include "core/Theme.h"
#include "services/RigLibrary.h"
#include "services/Services.h"
#include "widgets/DragScroller.h"
#include "widgets/Popover.h"
#include "widgets/TextField.h"
#include "widgets/form/FormControls.h"

namespace t3k::ui {

class ShareRigPanel : public Popover {
public:
  explicit ShareRigPanel(Services& services);
  void show(juce::Component& anchor);
  void paint(juce::Graphics& g) override;

private:
  void save(bool keep);
  void status(const juce::String& text);

  Services& services_;
  TextField name_, creator_, style_;
  FormButton cancel_{"Cancel", FormButton::outlined()};
  FormButton keep_{"Keep in Library", FormButton::outlined()};
  FormButton export_{"Export File", FormButton::cta()};
  juce::String status_;
  std::unique_ptr<juce::FileChooser> chooser_;
  AsyncScope scope_;
};

class CommunityRigsPanel : public Popover {
public:
  explicit CommunityRigsPanel(Services& services);
  bool keyPressed(const juce::KeyPress& key) override;
  bool keyStateChanged(bool down) override;
  void focusOfChildComponentChanged(FocusChangeType) override;
  void show(juce::Component& anchor);
  void stop();
  void paint(juce::Graphics& g) override;
  std::function<void()> onLoaded;

private:
  void refresh();
  void rebuild();
  void select(int index);
  void updatePreview();
  void choose();
  void store();
  void prepare();
  void load();
  void status(const juce::String& text);
  const rigs::Recipe* selected() const;

  Services& services_;
  RigResolver resolver_;
  library::Shelf shelf_;
  int selection_ = -1;
  bool pendingCopy_ = false, confirmingRemove_ = false, downloading_ = false;
  juce::String filter_ = "All";
  juce::String status_;
  Backend::RigAction apply_;

  TextField search_;
  FormButton filterButton_{"All", FormButton::outlined()};
  FormButton open_{"Open File", FormButton::outlined()};
  FormButton close_{"Close", FormButton::outlined()};
  FormButton creator_{"", FormButton::text(13, false, theme::kLinkBlue)};
  FormButton store_{"Keep", FormButton::outlined()};
  // Return can repeat while focus moves from Download to Cancel to the panel.
  bool returnHeld_ = false;
  struct ActionButton final : FormButton {
    ActionButton(const juce::String& text, bool& latch) : FormButton(text, FormButton::cta()), held(latch) {}
    bool keyPressed(const juce::KeyPress& key) override {
      if (key.isKeyCode(juce::KeyPress::returnKey)) {
        if (held) return true;
        held = true;
      }
      return FormButton::keyPressed(key);
    }
    bool& held;
  };
  ActionButton prepare_{"Download Models", returnHeld_};
  ActionButton cancel_{"Cancel", returnHeld_};
  ActionButton load_{"Load Rig", returnHeld_};
  juce::Component list_, details_;
  DragScroller listView_{DragScroller::Axis::vertical, DragScroller::Keys::none};
  DragScroller detailView_{DragScroller::Axis::vertical, DragScroller::Keys::none};
  juce::OwnedArray<Clickable> rows_, links_;
  std::unique_ptr<juce::FileChooser> chooser_;
  AsyncScope scope_;
};

}  // namespace t3k::ui
