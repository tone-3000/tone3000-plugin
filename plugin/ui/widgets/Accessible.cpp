#include "Accessible.h"

#include <utility>

namespace t3k::ui::a11y {

namespace {

class ReadOnlyText : public juce::AccessibilityTextValueInterface {
public:
  explicit ReadOnlyText(std::function<juce::String()> read) : read_(std::move(read)) {}
  bool isReadOnly() const override { return true; }
  juce::String getCurrentValueAsString() const override { return read_(); }
  void setValueAsString(const juce::String&) override {}

private:
  std::function<juce::String()> read_;
};

juce::AccessibilityHandler::Interfaces interfacesOf(Spec& spec) {
  if (spec.value) spec.interfaces.value = std::make_unique<ReadOnlyText>(std::move(spec.value));
  return std::move(spec.interfaces);
}

class Handler : public juce::AccessibilityHandler {
public:
  Handler(juce::Component& component, Spec spec)
      : juce::AccessibilityHandler(component, spec.role, std::move(spec.actions), interfacesOf(spec)),
        title_(std::move(spec.title)),
        help_(std::move(spec.help)),
        checked_(std::move(spec.checked)),
        expanded_(std::move(spec.expanded)) {}

  juce::String getTitle() const override { return title_ ? title_() : juce::AccessibilityHandler::getTitle(); }
  juce::String getHelp() const override { return help_ ? help_() : juce::AccessibilityHandler::getHelp(); }
  juce::AccessibleState getCurrentState() const override {
    auto state = juce::AccessibilityHandler::getCurrentState();
    if (checked_) state = checked_() ? state.withCheckable().withChecked() : state.withCheckable();
    if (expanded_) state = expanded_() ? state.withExpandable().withExpanded() : state.withExpandable().withCollapsed();
    return state;
  }

private:
  std::function<juce::String()> title_, help_;
  std::function<bool()> checked_, expanded_;
};

}  // namespace

std::unique_ptr<juce::AccessibilityHandler> handler(juce::Component& component, Spec spec) {
  return std::make_unique<Handler>(component, std::move(spec));
}

std::unique_ptr<juce::AccessibilityHandler> checkable(juce::Component& component, juce::AccessibilityRole role,
                                                      std::function<void()> choose, std::function<bool()> checked) {
  Spec spec;
  spec.role = role;
  spec.actions.addAction(juce::AccessibilityActionType::press, choose);
  if (role == juce::AccessibilityRole::toggleButton) spec.actions.addAction(juce::AccessibilityActionType::toggle, choose);
  spec.checked = std::move(checked);
  return handler(component, std::move(spec));
}

std::unique_ptr<juce::AccessibilityHandler> comboBox(juce::Component& component, std::function<juce::String()> value,
                                                     std::function<void()> open, std::function<bool()> isOpen,
                                                     const juce::String& help) {
  const auto press = [&component, show = std::move(open)] {
    if (component.isShowing() && component.getWantsKeyboardFocus()) component.grabKeyboardFocus();
    show();
  };
  Spec spec;
  spec.role = juce::AccessibilityRole::comboBox;
  spec.actions.addAction(juce::AccessibilityActionType::press, press);
  spec.actions.addAction(juce::AccessibilityActionType::showMenu, press);
  spec.value = std::move(value);
  spec.expanded = std::move(isOpen);
  if (help.isNotEmpty()) spec.help = fixed(help);
  return handler(component, std::move(spec));
}

std::function<juce::String()> fixed(juce::String text) {
  return [fixedText = std::move(text)] { return fixedText; };
}

void valueChanged(juce::Component& component) {
  if (auto* h = component.getAccessibilityHandler()) h->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
}

juce::Component* focusFirst(juce::Component& scope) {
  if (!scope.isShowing()) return nullptr;
  const auto order = juce::KeyboardFocusTraverser().getAllComponents(&scope);
  if (order.empty()) return nullptr;
  order.front()->grabKeyboardFocus();
  return order.front();
}

bool FocusReturn::remember(const juce::Component& scope) {
  auto* focused = juce::Component::getCurrentlyFocusedComponent();
  opener_ = focused != nullptr && scope.isParentOf(focused) ? focused : nullptr;
  return remembered();
}

bool FocusReturn::restore(juce::Component* fallback) {
  juce::Component::SafePointer<juce::Component> opener = std::exchange(opener_, nullptr);
  if (opener != nullptr && opener->isShowing() && opener->isEnabled() && opener->getWantsKeyboardFocus()) {
    opener->grabKeyboardFocus();
    return true;
  }
  return fallback != nullptr && focusFirst(*fallback) != nullptr;
}

bool isContextMenuKey(const juce::KeyPress& key) {
  return (key.isKeyCode(juce::KeyPress::F10Key) && key.getModifiers().isShiftDown()) || key.isKeyCode(kApplicationsKey);
}

}  // namespace t3k::ui::a11y
