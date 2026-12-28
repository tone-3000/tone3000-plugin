#include "Drive.h"
#include "Host.h"
#include "MockBackend.h"
#include "Scenarios.h"
#include "core/EqMatch.h"
#include "core/EqMath.h"
#include "services/AudioClip.h"
#include "views/block/EqMatchView.h"

#include <algorithm>
#include <limits>

namespace t3k::ui::testbed {
namespace {

struct EqMatchTests : juce::UnitTest {
  EqMatchTests() : juce::UnitTest("Match EQ", "ui") {}

  void runTest() override {
    beginTest("silence, non-finite samples and non-local URLs fail closed");
    juce::AudioBuffer<float> silent(1, 48000);
    silent.clear();
    expect(!match::analyse(silent, 48000));
    silent.setSample(0, 0, std::numeric_limits<float>::infinity());
    expect(!match::analyse(silent, 48000));
    expect(!match::reference(juce::URL("https://test.invalid/reference.wav")));

    beginTest("matching identical material ignores level and preserves opposite polarity stereo");
    const auto source = MockBackend::matchPhrase(false);
    const auto target = MockBackend::matchPhrase(true);
    const int frames = static_cast<int>(source.size());
    juce::AudioBuffer<float> input(2, frames);
    input.copyFrom(0, 0, source.data(), frames);
    input.copyFrom(1, 0, source.data(), frames);
    input.applyGain(1, 0, frames, -1.0f);
    const auto a = match::analyse(input, 48000);
    input.applyGain(0.125f);
    const auto quieter = match::analyse(input, 48000);
    input.copyFrom(0, 0, target.data(), frames);
    input.copyFrom(1, 0, target.data(), frames);
    const auto b = match::analyse(input, 48000);
    expect(a && b && quieter);
    if (!a || !b || !quieter) return;
    const std::vector<EqBand> bands{
        {EqBandType::lowshelf, 85, 2, 0.71}, {EqBandType::bell, 220, -2.5, 1.2},
        {EqBandType::bell, 800, 3, 0.9}, {EqBandType::bell, 2200, 1.5, 1.4},
        {EqBandType::bell, 4500, -1, 2}, {EqBandType::highcut, 9500, 0, 0.71}};
    const auto same = match::fit(*a, *quieter, bands, 48000, {});
    expect(static_cast<bool>(same));
    if (same) for (const auto delta : *same) expect(std::abs(delta) < 0.01);

    beginTest("the fit corrects both peaks and honours cuts, bass protection and the combined limit");
    match::Options options;
    options.limitDb = 3;
    options.amount = 1;
    const auto result = match::fit(*b, *a, bands, 48000, options);
    expect(static_cast<bool>(result));
    if (result) {
      expect((*result)[0] == 0 && (*result)[5] == 0);
      expect((*result)[2] < -0.5 && (*result)[3] > 0.5);
      auto changed = bands;
      for (size_t i = 0; i < bands.size(); ++i) {
        expect(std::abs((*result)[i]) <= 3);
        changed[i].gainDb += (*result)[i];
      }
      std::vector<double> hz;
      for (int i = 20; i <= 20000; i += 5) hz.push_back(i);
      const auto before = eq::responseDb(bands, 48000, hz);
      const auto after = eq::responseDb(changed, 48000, hz);
      for (size_t i = 0; i < hz.size(); ++i)
        expect(std::abs(before[i] - after[i]) <= (hz[i] <= 120 ? 0.501 : 3.001));
    }

    beginTest("a bell just above the protected range stays within 0.5 dB through 120 Hz");
    match::Spectrum flat{}, bassBoost{};
    bassBoost.fill(-24);
    std::fill_n(bassBoost.begin(), 24, 0.0);
    auto edge = bands;
    edge[1] = {EqBandType::bell, 151, 0, 2};
    for (size_t i = 2; i <= 4; ++i) edge[i].freqHz = 120;  // leave just the 151 Hz bell editable
    const auto protectedFit = match::fit(bassBoost, flat, edge, 48000, options);
    expect(protectedFit && (*protectedFit)[1] > 0.5);
    if (protectedFit) {
      std::vector<double> hz;
      for (int i = 200; i <= 1200; ++i) hz.push_back(i / 10.0);
      const auto before = eq::responseDb(edge, 48000, hz);
      for (size_t i = 0; i < edge.size(); ++i) edge[i].gainDb += (*protectedFit)[i];
      const auto after = eq::responseDb(edge, 48000, hz);
      double peak = 0;
      for (size_t i = 0; i < hz.size(); ++i) peak = std::max(peak, std::abs(after[i] - before[i]));
      expect(peak <= 0.501);
    }

    beginTest("zero amount is neutral and unsupported frequencies do not create boosts");
    options.amount = 0;
    const auto zero = match::fit(*b, *a, bands, 48000, options);
    expect(zero && *zero == EqMatchCapture::Changes{});
    match::Spectrum absent;
    absent.fill(-120);
    expect(!match::fit(*b, absent, bands, 48000, {}));

    beginTest("Listen leaves A selected until the user previews B, then Cancel or Apply closes the editor");
    const auto fixtures = Fixtures::load(fixturesDir().getChildFile("scenarios.json"));
    for (const bool apply : {false, true}) {
      const auto* scenario = fixtures.find(apply ? "main-detail-eq-match-original" : "main-detail-eq-match-ready");
      if (!scenario) { expect(false, "Missing scenario"); return; }
      const auto* driveScenario = driveFor(scenario->id);
      if (!driveScenario) { expect(false, "Missing drive"); return; }
      MockBackend backend(scenario->data);
      ScaledHost host(backend, *scenario, fixtures.root);
      auto& root = host.pluginRoot();
      drive::wait(400);
      const auto revision = backend.chainRevision();
      (*driveScenario)(root, backend);
      auto* button = drive::buttonNamed(root, apply ? "Apply EQ" : "Cancel");
      expect(button && button->isEnabled());
      expect(backend.hasMatch() && backend.comparingMatch() == !apply);
      if (apply) {
        // The original scenario finishes analysis without clicking either side.
        auto* original = drive::buttonNamed(root, "A Original");
        auto* matched = drive::buttonNamed(root, "B Matched");
        expect(original && original->getToggleState() && matched && !matched->getToggleState());
        drive::clickByHelp(root, "Fine:");
        expect(!backend.comparingMatch(), "Adjusting the proposal must leave A audible.");
        drive::clickByHelp(root, "B Matched:");
        expect(backend.comparingMatch());
        drive::clickByHelp(root, "A Original:");
        expect(!backend.comparingMatch());
      }
      expect(backend.chainRevision() == revision);
      expect(drive::unnamedFocusables(root).isEmpty());
      if (button) drive::click(root, *button);
      drive::wait(100);
      expect(!backend.hasMatch());
      expect(backend.chainRevision() == revision + (apply ? 1u : 0u));
      expect(drive::buttonNamed(root, "Apply EQ") == nullptr);
    }

    beginTest("Turning the output down keeps the comparison open");
    if (const auto* ready = fixtures.find("main-detail-eq-match-ready"); ready && driveFor(ready->id)) {
      MockBackend backend(ready->data.clone());
      ScaledHost host(backend, *ready, fixtures.root);
      drive::wait(400);
      (*driveFor(ready->id))(host.pluginRoot(), backend);
      expect(backend.comparingMatch());
      backend.bumpOutput();
      drive::wait(700);
      expect(backend.hasMatch() && backend.comparingMatch());
      drive::clickByHelp(host.pluginRoot(), "A Original:");
      expect(backend.hasMatch() && !backend.comparingMatch());
      drive::clickByHelp(host.pluginRoot(), "B Matched:");
      expect(backend.hasMatch() && backend.comparingMatch());

      beginTest("Listen checks the current block while the editor is waiting for a drag to settle");
      const auto pending = backend.getChainState(-1);
      if (const auto* lane = pending["chain"].getArray())
        for (const auto& item : *lane)
          if (auto* params = item["params"].getDynamicObject()) params->setProperty("mix", 0.0);
      drive::clickByHelp(host.pluginRoot(), "Listen:");
      expect(!backend.hasMatch(), "A dry block cannot start another take.");
    } else {
      expect(false, "Missing scenario");
    }

    beginTest("Swap dismisses B without a chain edit and a hidden card cannot accept a late recording");
    const auto* scenario = fixtures.find("main-detail-eq-match-ready");
    if (!scenario || !driveFor(scenario->id)) { expect(false, "Missing match drive"); return; }
    MockBackend backend(scenario->data);
    ScaledHost host(backend, *scenario, fixtures.root);
    auto& root = host.pluginRoot();
    drive::wait(400);
    const auto revision = backend.chainRevision();
    (*driveFor(scenario->id))(root, backend);
    expect(backend.comparingMatch());
    drive::clickByHelp(root, "Swap:");
    expect(root.browserShown());
    expect(!backend.hasMatch() && !backend.comparingMatch());
    expect(backend.chainRevision() == revision);
    root.setBrowserShown(false);
    auto* listen = drive::buttonNamed(root, "Listen");
    auto* apply = drive::buttonNamed(root, "Apply EQ");
    if (!listen || !apply) { expect(false, "The original card should remain mounted"); return; }
    expect(listen->isEnabled() && !apply->isEnabled());
    listen->onClick();
    expect(backend.hasMatch());
    root.openSettings();
    expect(!backend.hasMatch(), "Settings covers the card before another clock tick.");
    root.closeSettings();
    drive::wait(100);

    auto* view = listen->findParentComponentOfClass<EqMatchView>();
    if (!view) { expect(false, "No Match EQ panel"); return; }
    juce::TemporaryFile file(".wav");
    const auto wav = AudioClip::encodeWav24(target);
    expect(file.getFile().replaceWithData(wav.getData(), wav.getSize()));
    view->filesDropped({file.getFile().getFullPathName()}, 0, 0);
    // Hide before pumping messages, even if the worker has already posted
    // its answer. The next message loop must not restore the retired take.
    root.setTunerShown(true);
    root.setTunerShown(false);
    drive::wait(500);
    expect(!listen->isEnabled() && !apply->isEnabled());
    expect(!backend.hasMatch() && backend.chainRevision() == revision);
  }
};

EqMatchTests eqMatchTests;
}  // namespace
}  // namespace t3k::ui::testbed
