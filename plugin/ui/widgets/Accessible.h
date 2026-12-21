// What the custom controls share on their screen-reader side, so each one
// states only what is its own: one handler built from a Spec, the event a
// changed value raises, and the keyboard's two standard moves (into a screen,
// and the context-menu key). Named groups are in AccessibleGroup.h.
//
// Nothing here paints, takes the pointer or moves focus on a click: a control
// that uses it looks and behaves the same to a mouse or a finger.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace t3k::ui::a11y {

// What a control tells a screen reader beyond its title and description
// (Component::setTitle / setDescription). Every field is optional.
struct Spec {
  juce::AccessibilityRole role = juce::AccessibilityRole::unspecified;
  juce::AccessibilityActions actions;
  // A read-only text value ("12 percent"). A value the reader can set goes
  // in `interfaces.value` instead.
  std::function<juce::String()> value;
  juce::AccessibilityHandler::Interfaces interfaces;
  // The name, when it is computed (unset: the component's title).
  std::function<juce::String()> title;
  // Spoken help, usually the keys (unset: the component's help text). The
  // hint bar reads Component::getHelpText and never sees this.
  std::function<juce::String()> help;
  // Set: the control is checkable / expandable, in this state.
  std::function<bool()> checked;
  std::function<bool()> expanded;
};

std::unique_ptr<juce::AccessibilityHandler> handler(juce::Component& component, Spec spec);

// A row that is a radio button or a checkbox (role toggleButton): `choose`
// on press, checked while `checked()`.
std::unique_ptr<juce::AccessibilityHandler> checkable(juce::Component& component, juce::AccessibilityRole role,
                                                      std::function<void()> choose, std::function<bool()> checked);

// A custom select: the chosen option as its value, `open` on press or
// show-menu (focusing the control first, so the list hands focus back),
// expanded while `isOpen()`.
std::unique_ptr<juce::AccessibilityHandler> comboBox(juce::Component& component, std::function<juce::String()> value,
                                                     std::function<void()> open, std::function<bool()> isOpen,
                                                     const juce::String& help = {});

// A fixed string for Spec::help or Spec::title.
std::function<juce::String()> fixed(juce::String text);

// Tell a screen reader the control's value changed. JUCE drops the event
// when no screen reader is listening.
void valueChanged(juce::Component& component);

// Focus the first control in `scope`'s Tab order, as a screen opens from
// the keyboard. Returns it, or nullptr when `scope` has none showing.
juce::Component* focusFirst(juce::Component& scope);

// The control that had keyboard focus when a screen, dialog or menu opened
// over it, so focus can go back there when that closes. A mouse or touch
// open remembers nothing (no click focuses a control), and then restoring
// does nothing: the host keeps its keys.
class FocusReturn {
public:
  // Note the focused control if it is inside `scope`; forget any other.
  // Returns whether there was one.
  bool remember(const juce::Component& scope);
  bool remembered() const { return opener_ != nullptr; }
  // Focus the remembered control if it can still take it, else the first
  // control in `fallback` (if given), and forget it. Returns whether focus
  // moved.
  bool restore(juce::Component* fallback = nullptr);
  void forget() { opener_ = nullptr; }

private:
  juce::Component::SafePointer<juce::Component> opener_;
};

// JUCE's code for the Windows Applications (menu) key: VK_APPS with the
// extended-key bit, which keeps it from reading as ']'. Windows reports it
// as a key state, not a press; PluginRoot::FocusPolicy turns it into one.
inline constexpr int kApplicationsKey = 0x1005d;

// Shift+F10 or the Applications key: the keyboard's context menu.
bool isContextMenuKey(const juce::KeyPress& key);

// A control with a keyboard / screen-reader way to its context menu or
// Advanced panel. PluginRoot sends the context-menu key to the nearest one
// at or above the focused control.
class ContextMenuTarget {
public:
  virtual ~ContextMenuTarget() = default;
  virtual void keyboardContextMenu() = 0;
};

}  // namespace t3k::ui::a11y
