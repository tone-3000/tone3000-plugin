#include "Clickable.h"

#include "Accessible.h"
#include "DragScroller.h"
#include "core/Help.h"

namespace t3k::ui {

Clickable::Clickable(const juce::String& text) : juce::Button(text) {
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(false);
}

juce::String Clickable::accessibleName() const {
  if (getTitle().isNotEmpty()) return getTitle();
  if (getButtonText().isNotEmpty()) return getButtonText();
  if (getName().isNotEmpty()) return getName();  // owners name text-less buttons for the testbed
  return help::lead(getHelpText());
}

// The hint for a screen reader: without the lead that repeats the name, then
// the keys. A title that stands in for the hint's short lead ("Solo left"
// for "Solo L: ...") counts as that lead. The hint bar keeps the whole hint.
juce::String Clickable::spokenHelp() const {
  const auto hint = getHelpText();
  const auto hintLead = help::lead(hint);
  const bool titled = getTitle().isNotEmpty() && hint.startsWith(hintLead + ":");
  auto text = help::spokenHelp(titled ? hintLead : accessibleName(), hint);
  const auto keys = spokenKeys();
  if (keys.isEmpty()) return text;
  if (text.isNotEmpty() && !text.endsWithChar('.')) text << ".";
  return (text + " " + keys).trim();
}

// juce::Button's own handler is not public; this is the part of it we use
// (a pressable button, checked when toggleable) with our naming. A screen
// reader's press focuses the button first, so a popover it opens hands focus
// back on close.
std::unique_ptr<juce::AccessibilityHandler> Clickable::createAccessibilityHandler() {
  const auto press = [this] {
    if (!isEnabled()) return;
    if (isShowing()) grabKeyboardFocus();
    triggerClick();
  };
  a11y::Spec spec;
  spec.role = isToggleable() ? juce::AccessibilityRole::toggleButton : juce::AccessibilityRole::button;
  spec.actions.addAction(juce::AccessibilityActionType::press, press);
  if (isToggleable()) {
    spec.actions.addAction(juce::AccessibilityActionType::toggle, press);
    spec.checked = [this] { return getToggleState(); };
  }
  if (auto* menu = dynamic_cast<a11y::ContextMenuTarget*>(this))
    spec.actions.addAction(juce::AccessibilityActionType::showMenu, [this, menu] {
      if (!isEnabled()) return;
      if (isShowing()) grabKeyboardFocus();
      menu->keyboardContextMenu();
    });
  spec.title = [this] { return accessibleName(); };
  spec.help = [this] { return spokenHelp(); };
  return a11y::handler(*this, std::move(spec));
}

// The button's own handler runs before the viewport's listeners, so on the
// release the pan is still in progress here.
void Clickable::mouseDrag(const juce::MouseEvent& e) {
  if (DragScroller::panning(*this)) setState(buttonNormal);
  else juce::Button::mouseDrag(e);
}

void Clickable::mouseUp(const juce::MouseEvent& e) {
  if (DragScroller::panning(*this)) setState(buttonNormal);
  else juce::Button::mouseUp(e);
}

}  // namespace t3k::ui
