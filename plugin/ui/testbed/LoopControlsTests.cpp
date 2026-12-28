#include "views/LoopPanel.h"
#include "MockBackend.h"
#include "services/AudioDeviceStore.h"

namespace t3k::ui::testbed {
struct LoopControlsTests final : juce::UnitTest {
  LoopControlsTests() : UnitTest("Loop player controls", "ui") {}
  void runTest() override {
    beginTest("Hiding the controls stops playback and retains both recordings");
    InputLoop deck;
    deck.prepare(8000);
    MockBackend backend(juce::JSON::parse("{}"));
    AudioDeviceStore device(backend);
    LoopPanel panel(deck, device);
    panel.showButtons(true);
    expect(panel.input.isVisible() && panel.output.isVisible());
    expect(panel.input.getTitle().isNotEmpty() && panel.output.getTitle().isNotEmpty());
    expect(deck.record());
    juce::AudioBuffer<float> data(2, 256);
    data.clear();
    deck.input(data, InputLoop::Route::stereo);
    expect(deck.play());
    deck.input(data, InputLoop::Route::stereo);
    expect(deck.printPass());
    deck.output(data, deck.input(data, InputLoop::Route::stereo));
    expect(deck.status().hasPrint);
    panel.showButtons(false);
    expect(!panel.input.isVisible() && !panel.output.isVisible());
    expect(deck.status().mode == InputLoop::Mode::stopped);
    panel.showButtons(true);
    expect(deck.saved(false) && deck.saved(true));
    expect(deck.status().mode == InputLoop::Mode::stopped);
    // Hide requests a fade back to live input. A restart during that
    // fade would jump straight to the start at the old playback gain.
    expect(!deck.play());
    deck.input(data, InputLoop::Route::stereo);
    beginTest("Closing the editor cannot leave the loop running");
    {
      LoopPanel other(deck, device);
      expect(deck.play());
    }
    expect(deck.status().mode == InputLoop::Mode::stopped);

    beginTest("Muting live input leaves playback available and holding Enter cannot clear a take");
    struct Root : juce::Component, OverlayHost {
      juce::Component& overlayLayer() override { return *this; }
    } root;
    root.setSize(800, 600);
    root.addAndMakeVisible(panel.input);
    const auto setInput = [&](bool hear, const char* permission) {
      auto state = juce::JSON::parse(R"({"deviceTypes":[],"deviceOpen":true,"inputChannels":[{"active":true}]})");
      state.getDynamicObject()->setProperty("hearYourself", hear);
      state.getDynamicObject()->setProperty("micPermission", permission);
      backend.setDevice(state);
    };
    setInput(false, "granted");
    panel.input.onClick();
    auto* clear = panel.findChildWithID("loopClear");
    auto* transport = dynamic_cast<juce::Button*>(panel.findChildWithID("loopTransport"));
    auto* file = panel.findChildWithID("loopFile");
    expect(clear && transport && file);
    if (!clear || !transport || !file) return;
    expect(transport->isEnabled() && transport->getButtonText() == "Play");
    const auto enter = [&] {
      expect(clear->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
      auto drained = std::make_shared<bool>(false);
      juce::MessageManager::callAsync([drained] { *drained = true; });
      for (int i = 0; i < 300 && !*drained; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
      expect(*drained);
    };
    enter();
    expect(panel.getDescription().contains("Clear this audio"));
    enter();
    expect(deck.saved(false) != nullptr);
    clear->keyStateChanged(false);
    enter();
    expect(deck.saved(false) == nullptr);
    expect(deck.saved(true) != nullptr);

    beginTest("A failed import shows its error while live input is muted");
    expect(!transport->isEnabled() && panel.getDescription().contains("Input muted"));
    expect(file->isEnabled());
    const juce::TemporaryFile missing(".wav");
    panel.transfer(missing.getFile(), false, false);
    for (int i = 0; i < 300 && !file->isEnabled(); ++i)
      juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    expect(file->isEnabled() && panel.getDescription().contains("Choose a mono or stereo WAV"));
    expect(!transport->isEnabled() && !deck.saved(false));
    panel.dismiss();
    panel.input.onClick();

    beginTest("Only live recording needs an active, unmuted input and microphone permission");
    expect(panel.getDescription().contains("Input muted"));
    struct Cache : juce::CachedComponentImage {
      int invalidations = 0;
      bool invalidateAll() override { ++invalidations; return true; }
      bool invalidate(const juce::Rectangle<int>&) override { return invalidateAll(); }
      void paint(juce::Graphics&) override {}
      void releaseResources() override {}
    };
    auto* cache = new Cache();
    panel.setCachedComponentImage(cache);
    const int idle = cache->invalidations;
    panel.showButtons(true);
    expectEquals(cache->invalidations, idle, "An unchanged stopped loop should not repaint.");
    setInput(true, "denied");
    panel.showButtons(true);
    expect(cache->invalidations > idle);
    expect(!transport->isEnabled() && panel.getDescription().contains("microphone access"));
    expect(file->isEnabled());
    backend.setDevice(juce::JSON::parse(R"({"deviceTypes":[],"deviceOpen":true,"inputChannels":[]})"));
    panel.showButtons(true);
    expect(!transport->isEnabled() && panel.getDescription().contains("Select an audio input"));
    expect(file->isEnabled());
    backend.setDevice(juce::JSON::parse(R"({"deviceTypes":[],"deviceOpen":true,"inputChannels":[{"active":false}]})"));
    transport->onClick();
    expect(deck.status().mode == InputLoop::Mode::stopped);
    setInput(true, "granted");
    panel.showButtons(true);
    expect(transport->isEnabled() && transport->getButtonText() == "Record");
    // Permission may change after the timer's last refresh but before the click.
    setInput(true, "denied");
    transport->onClick();
    expect(deck.status().mode == InputLoop::Mode::stopped);
    setInput(true, "granted");
    panel.showButtons(true);
    transport->onClick();
    expect(deck.status().mode == InputLoop::Mode::recording);
    const int recording = cache->invalidations;
    deck.input(data, InputLoop::Route::stereo);
    panel.showButtons(true);
    expect(cache->invalidations > recording, "Progress still repaints while recording.");
    panel.showButtons(false);
  }
};
static LoopControlsTests loopControlsTests;
}  // namespace t3k::ui::testbed
