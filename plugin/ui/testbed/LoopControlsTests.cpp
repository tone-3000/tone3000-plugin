#include "views/LoopPanel.h"

namespace t3k::ui::testbed {
namespace {
struct LoopControlsTests final : juce::UnitTest {
  LoopControlsTests() : UnitTest("Loop player controls", "ui") {}
  void runTest() override {
    beginTest("Hiding the controls stops playback and retains both recordings");
    InputLoop deck;
    deck.prepare(8000);
    LoopPanel panel(deck);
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
      LoopPanel other(deck);
      expect(deck.play());
    }
    expect(deck.status().mode == InputLoop::Mode::stopped);
  }
};
static LoopControlsTests loopControlsTests;
}
}  // namespace t3k::ui::testbed
