#include "Drive.h"
#include "Host.h"
#include "views/GateGroup.h"
#include "views/settings/SettingsScreen.h"

#include <array>

namespace t3k::ui::testbed {
namespace {

// A constant -70 dBFS RMS level with zero DC. The block size deliberately
// crosses the meter's window boundaries between message-thread polls.
void feedQuietInput(GateLearn& meter) {
  std::array<float, 254> block{};
  for (size_t i = 0; i < block.size(); ++i)
    block[i] = i % 2 == 0 ? 0.00031623f : -0.00031623f;
  for (int i = 0; i < 568; ++i)
    meter.process(block.data(), nullptr, static_cast<int>(block.size()), 48000, 1);
}

struct Gestures final : juce::AudioProcessorParameter::Listener {
  explicit Gestures(juce::AudioProcessorParameter& param) : parameter(param) { parameter.addListener(this); }
  ~Gestures() override { parameter.removeListener(this); }
  void parameterValueChanged(int, float) override { ++writes; }
  void parameterGestureChanged(int, bool starting) override {
    if (starting) ++starts;
    else ++ends;
  }
  juce::AudioProcessorParameter& parameter;
  int writes = 0, starts = 0, ends = 0;
};

struct GateLearnTests final : juce::UnitTest {
  GateLearnTests() : juce::UnitTest("Smart Noise Gate", "ui") {}

  void runTest() override {
    beginTest("The ordinary gate deck stays the same size and keeps all three knobs");
    const auto fixtures = Fixtures::load(fixturesDir().getChildFile("scenarios.json"));
    const auto* scenario = fixtures.find("main-mono");
    expect(scenario != nullptr);
    if (scenario == nullptr) return;
    MockBackend backend(scenario->data);
    auto* meter = backend.gateLearn();
    expect(meter != nullptr);
    if (meter == nullptr) return;
    ScaledHost host(backend, *scenario, fixtures.root);
    auto& root = host.pluginRoot();
    auto& prefs = root.services().prefs;
    auto* gate = dynamic_cast<GateGroup*>(drive::find(root, [](juce::Component& c) {
      return dynamic_cast<GateGroup*>(&c) != nullptr && c.isVisible();
    }));
    expect(gate != nullptr);
    if (gate == nullptr) return;
    gate->keyboardContextMenu();
    auto* deck = dynamic_cast<GateDeckPanel*>(drive::find(root.overlayLayer(), [](juce::Component& c) {
      return dynamic_cast<GateDeckPanel*>(&c) != nullptr;
    }));
    expect(deck != nullptr);
    if (deck == nullptr) return;
    const auto button = [&](const char* name) { return drive::buttonNamed(*deck, name); };
    const auto click = [&](const char* name) {
      auto* target = button(name);
      expect(target != nullptr, juce::String("Expected button ") + name);
      if (target != nullptr) drive::click(root, *target);
    };
    const auto waitFor = [&](const char* name) {
      for (int i = 0; i < 50 && button(name) == nullptr; ++i) drive::wait(20);
      expect(button(name) != nullptr, juce::String("Expected button ") + name);
    };
    auto* threshold = backend.parameter("gateThreshold");
    threshold->setValueNotifyingHost(0.2f);
    const auto initial = threshold->getValue();
    Gestures gestures(*threshold);
    const auto ordinary = deck->getBounds();
    expectEquals(ordinary.getHeight(), GateDeckPanel::kHeight);
    expectEquals(ordinary.getWidth(), GateDeckPanel::kWidth);
    expectEquals(deck->getNumChildComponents(), 3);
    expect(button("Learn") == nullptr);
    auto* release = deck->getChildComponent(0);
    const auto knobBefore = root.getLocalArea(release, release->getLocalBounds());

    beginTest("Advanced Tools alone leaves the original Gate panel and sound unchanged");
    prefs.setBool(UiPrefs::kAdvancedTools, true);
    expect(button("Learn") == nullptr);
    expect(deck->getBounds() == ordinary);
    expectEquals(gestures.writes, 0);

    beginTest("Show Smart Noise Gate opts in without applying or enabling the gate");
    {
      SettingsScreen screen(root.services(), SettingsScreen::Tab::plugin);
      screen.setSize(1024, 578);
      screen.setVisible(true);
      auto* toggle = drive::buttonNamed(screen, "Show Smart Noise Gate");
      expect(toggle != nullptr);
      if (!toggle) return;
      expect(!toggle->getToggleState());
      toggle->onClick();
      expect(prefs.getBool(UiPrefs::kShowGateLearn, false));
      expectEquals(gestures.writes, 0);
    }
    expect(deck->getHeight() > ordinary.getHeight());
    expectEquals(deck->getBottom(), ordinary.getBottom());
    expect(root.getLocalArea(release, release->getLocalBounds()) == knobBefore);
    expect(root.getLocalBounds().contains(root.getLocalArea(deck, deck->getLocalBounds())));
    expect(drive::unnamedFocusables(*deck).isEmpty());

    beginTest("Cancel during capture and after the recommendation both leave the host untouched");
    click("Learn");
    expect(button("Apply") == nullptr);
    click("Cancel");
    feedQuietInput(*meter);
    expect(button("Learn") != nullptr);
    const auto preview = [&] {
      click("Learn");
      feedQuietInput(*meter);
      waitFor("Apply");
    };
    preview();
    if (auto* apply = button("Apply")) {
      expect(apply->getHelpText().contains("-70 dBFS"));
      expect(apply->getHelpText().contains("-61 dB"));
    }
    click("Cancel");
    expectEquals(gestures.writes, 0);
    expectEquals(gestures.starts, 0);
    expect(juce::exactlyEqual(threshold->getValue(), initial));

    beginTest("Clipping offers retry, and clicking Apply writes one complete threshold gesture");
    backend.parameter("gateEnabled")->setValueNotifyingHost(0);
    const auto value = [&](const char* id) { return backend.parameter(id)->getValue(); };
    const auto releaseBefore = value("gateRelease"), holdBefore = value("gateHold");
    const auto rangeBefore = value("gateRange");
    click("Learn");
    const float clip = -1;
    meter->process(&clip, nullptr, 1, 48000, 1);
    waitFor("Try again");
    expect(button("Apply") == nullptr);
    click("Try again");
    feedQuietInput(*meter);
    waitFor("Apply");
    expectEquals(gestures.writes, 0);
    click("Apply");
    expectEquals(gestures.starts, 1);
    expectEquals(gestures.writes, 1);
    expectEquals(gestures.ends, 1);
    expectWithinAbsoluteError(threshold->getValue(), 0.39f, 0.0001f);
    expect(juce::exactlyEqual(value("gateEnabled"), 0.0f));
    expect(juce::exactlyEqual(value("gateRelease"), releaseBefore));
    expect(juce::exactlyEqual(value("gateHold"), holdBefore));
    expect(juce::exactlyEqual(value("gateRange"), rangeBefore));

    beginTest("Restarting audio invalidates the preview without a host edit");
    preview();
    meter->invalidate();
    click("Apply");
    expect(button("Try again") != nullptr);
    expectEquals(gestures.starts, 1);
    expectEquals(gestures.writes, 1);
    expectWithinAbsoluteError(threshold->getValue(), 0.39f, 0.0001f);
    click("Try again");
    meter->invalidate();
    waitFor("Try again");
    expect(button("Apply") == nullptr);
    expectEquals(gestures.starts, 1);
    deck->close();
    gate->keyboardContextMenu();

    beginTest("A host change supersedes an old suggestion");
    preview();
    threshold->setValueNotifyingHost(0.25f);
    click("Apply");
    expect(button("Try again") != nullptr);
    expect(juce::exactlyEqual(threshold->getValue(), 0.25f));
    expectEquals(gestures.starts, 1);

    beginTest("Hiding the suggestion does not apply it or disable other advanced tools");
    click("Try again");
    feedQuietInput(*meter);
    waitFor("Apply");
    prefs.setBool(UiPrefs::kShowGateLearn, false);
    expect(prefs.getBool(UiPrefs::kAdvancedTools, false));
    expect(deck->getBounds() == ordinary);
    expect(button("Apply") == nullptr);
    expectEquals(gestures.starts, 1);
    expect(juce::exactlyEqual(threshold->getValue(), 0.25f));
    prefs.setBool(UiPrefs::kShowGateLearn, true);
    expect(button("Learn") != nullptr && button("Apply") == nullptr);

    beginTest("Direct deck close, Escape and preference changes discard the measurement");
    click("Learn");
    gate->keyboardContextMenu();
    expect(!deck->isOpen());
    feedQuietInput(*meter);
    gate->keyboardContextMenu();
    preview();
    expect(deck->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    gate->keyboardContextMenu();
    click("Learn");
    prefs.setBool(UiPrefs::kAdvancedTools, false);
    feedQuietInput(*meter);
    expect(button("Apply") == nullptr);
    expect(deck->getBounds() == ordinary);
    expectEquals(deck->getNumChildComponents(), 3);
    expectEquals(gestures.starts, 1);
    expect(juce::exactlyEqual(threshold->getValue(), 0.25f));
    deck->close();
  }
};

GateLearnTests gateLearnTests;

}  // namespace
}  // namespace t3k::ui::testbed
