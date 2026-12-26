// Real dialog and clip worker, synthetic recording, fixture catalog. Hold the
// processor reply so selection, approval and cancellation are separate steps.
#include "views/modals/AudioSearchModal.h"

#include <cmath>

#include "Drive.h"
#include "MockBackend.h"
#include "MockSession.h"
#include "core/Design.h"

namespace t3k::ui::testbed {
namespace {

struct TestShell : Shell {
  void setExtraContentHeight(int, int) override {}
};

struct RecordingSession : MockSession {
  using MockSession::MockSession;
  std::vector<juce::MemoryBlock> uploads;
  int embeddings = 0;
  bool failNext = false;
  bool holdAudition = false;
  std::function<void()> onResolve;

  void resolveTone(int id, Reply<Tone> reply) override {
    if (holdAudition) return;
    if (onResolve) onResolve();
    MockSession::resolveTone(id, std::move(reply));
  }

  void stageAudio(const juce::String& name, const juce::MemoryBlock& wav, std::function<void(float)> progress,
                  Reply<juce::String> reply) override {
    uploads.push_back(wav);
    MockSession::stageAudio(name, wav, std::move(progress), std::move(reply));
  }

  void embedAudio(const juce::String& id, Reply<juce::var> reply) override {
    ++embeddings;
    if (std::exchange(failNext, false)) {
      juce::MessageManager::callAsync([reply = std::move(reply)] { reply(Result<juce::var>::fail("offline")); });
      return;
    }
    MockSession::embedAudio(id, std::move(reply));
  }
};

struct RecordingBackend : MockBackend {
  using MockBackend::MockBackend;
  int approvals = 0, loads = 0, cancels = 0;
  juce::StringArray requested;
  std::function<void(juce::String)> reply;

  ApprovedSearchRig approveSearchRig(int revision) override {
    ++approvals;
    return Backend::approveSearchRig(revision);
  }

  void cancelSearchRig() override { ++cancels; }

  void loadSearchRig(const juce::StringArray& chain, int, std::function<void(juce::String)> done) override {
    ++loads;
    requested = chain;
    reply = std::move(done);
  }
};

struct AudioRigModalTests : juce::UnitTest {
  AudioRigModalTests() : juce::UnitTest("AudioRigModal", "ui") {}

  bool require(bool ok, const juce::String& message = {}) {
    expect(ok, message);
    return ok;
  }

  static bool until(const std::function<bool()>& ready) {
    for (int i = 0; i < 400 && !ready(); ++i) drive::wait(10);
    return ready();
  }

  void runTest() override {
    beginTest("ordinary search stages the full clip and retries a spent upload");
    juce::TemporaryFile recording(juce::String(".wav"));
    const auto& file = recording.getFile();
    std::vector<float> samples(2 * AudioClip::kSampleRate);
    for (size_t i = 0; i < samples.size(); ++i) {
      const auto phase = juce::MathConstants<double>::twoPi * static_cast<double>(i) / AudioClip::kSampleRate;
      samples[i] = static_cast<float>(0.25 * std::sin(55 * phase) + 0.25 * std::sin(330 * phase));
    }
    const auto wav = AudioClip::encodeWav24(samples);
    if (!require(file.replaceWithData(wav.getData(), wav.getSize()))) return;
    const auto expected = [&](InstrumentFocus focus) {
      return AudioClip::read(file.createInputStream(), file.getFileName(), focus);
    };
    const auto mix = expected(InstrumentFocus::fullMix);
    const auto bass = expected(InstrumentFocus::bass);
    const auto guitar = expected(InstrumentFocus::guitar);
    if (!require(mix && guitar && bass && mix->wav != bass->wav && guitar->wav != bass->wav)) return;

    // The screenshot fixtures have only direct amps. Use two combined
    // amp/cab captures so Compare can offer a second pairing.
    const auto catalog = juce::JSON::parse(R"({"apiTones":[
      {"id":1, "gear":"pedal", "format":"nam", "title":"Boost", "a2_models_count":1,
       "models":[{"id":11, "name":"Boost", "model_url":"https://t3k-fixtures.local/models/11.nam"}]},
      {"id":2, "gear":"amp-cab", "format":"nam", "title":"Clean", "a2_models_count":1,
       "models":[{"id":22, "name":"Clean", "model_url":"https://t3k-fixtures.local/models/22.nam"}]},
      {"id":3, "gear":"amp-cab", "format":"nam", "title":"Crunch", "a2_models_count":1,
       "models":[{"id":33, "name":"Crunch", "model_url":"https://t3k-fixtures.local/models/33.nam"}]}
    ]})");
    const auto scenario = juce::JSON::parse(R"({"auth":true})");
    RecordingBackend backend(scenario);
    RecordingSession session(scenario, catalog);
    TestShell shell;
    UiPrefs prefs;
    Services services(backend, session, shell, prefs, false);
    auto modal = std::make_unique<AudioSearchModal>(ModalLayer::Backdrop{}, services);
    const auto button = [&](const char* name) { return drive::buttonNamed(*modal, name); };
    const auto press = [&](const char* name) {
      auto* control = button(name);
      if (!require(control && control->isEnabled(), name)) return;
      control->triggerClick();
      drive::wait(20);
    };
    const auto ready = [&] { return button("Search") && button("Search")->isEnabled(); };
    const auto drop = [&] { modal->filesDropped({file.getFullPathName()}, 0, 0); };
    const auto show = [&] {
      modal->setSize(design::kWidth, design::kHeight);
      modal->setVisible(true);
    };
    show();
    expect(!button("Guitar") && !button("Whole rig") && !ready());
    bool searched = false;
    modal->onSearch = [&](AudioSearch result) {
      searched = result.embedding.isArray() && result.clipName == file.getFileName();
    };
    drop();
    if (!require(until(ready))) return;
    expect(session.uploads.size() == 1 && session.uploads.front() == mix->wav);
    session.failNext = true;
    press("Search");
    if (!require(until(ready) && !searched)) return;
    press("Search");
    expect(until([&] { return searched; }));
    expect(session.uploads.size() == 2 && session.uploads.back() == mix->wav && backend.loads == 0);

    beginTest("only the chosen estimate uploads and a ready clip can change focus");
    modal = std::make_unique<AudioSearchModal>(ModalLayer::Backdrop{}, services);
    show();
    session.uploads.clear();
    session.embeddings = 0;
    int loaded = 0;
    modal->onRigLoaded = [&] { ++loaded; };
    press("Advanced");
    press("Bass");
    press("Whole rig");
    expect(drive::unnamedFocusables(*modal).isEmpty());
    expect(modal->getLocalBounds().reduced(ModalLayer::kPad).contains(modal->getChildComponent(0)->getBounds()));
    drop();
    if (!require(until(ready))) return;
    expect(session.uploads.size() == 1 && session.uploads.front() == bass->wav);
    press("Guitar");
    if (!require(until(ready))) return;
    expect(session.uploads.size() == 2 && session.uploads.back() == guitar->wav);

    beginTest("Best preselects one rig without loading it and Back preserves the clip");
    session.holdAudition = true;
    Tone preview;
    preview.id = 1;
    services.audition.start(preview, "ins-1");
    expect(services.audition.active());
    press("Search");
    if (!require(until([&] { return button("Rig 1") != nullptr; }))) return;
    session.holdAudition = false;
    expect(!services.audition.active(), "review restores the rig without access to the browser's Stop button");
    expect(button("Rig 1")->getToggleState() && !button("Rig 2") && backend.loads == 0);
    expect(button("Apply rig") && button("Apply rig")->isEnabled());
    expect(!modal->isInterestedInFileDrag({}));
    press("Back");
    if (!require(ready())) return;
    press("Compare");
    press("Search");
    if (!require(until([&] { return button("Rig 2") != nullptr; }))) return;
    expect(session.uploads.size() == 2 && session.embeddings == 1);
    expect(button("Apply rig") && !button("Apply rig")->isEnabled());
    expect(drive::unnamedFocusables(*modal).isEmpty());

    beginTest("Compare requires approval, allows retry and reports success only after loading");
    press("Rig 2");
    expect(button("Rig 2")->getToggleState() && !button("Rig 1")->getToggleState());
    expect(backend.approvals == 0 && backend.loads == 0 && loaded == 0);
    int resolutions = 0;
    session.onResolve = [&] {
      ++resolutions;
      expect(backend.approvals == 1 && backend.loads == 0);
    };
    press("Apply rig");
    if (!require(until([&] { return backend.loads == 1; }))) return;
    session.onResolve = {};
    expect(resolutions == 2 && backend.approvals == 1);
    expect(backend.requested.size() == 2 && static_cast<int>(juce::JSON::parse(backend.requested[0])["id"]) == 1 &&
           static_cast<int>(juce::JSON::parse(backend.requested[1])["id"]) == 3);
    expect(loaded == 0 && button("Apply rig") && !button("Apply rig")->isEnabled());
    backend.reply("Download failed.");
    if (!require(until([&] { return button("Apply rig") && button("Apply rig")->isEnabled(); }))) return;
    expect(loaded == 0);
    press("Apply rig");
    if (!require(until([&] { return backend.loads == 2; }))) return;
    press("Cancel");
    backend.reply({});
    drive::wait(20);
    expect(loaded == 0 && ready() && backend.cancels == 1);
    press("Search");
    if (!require(until([&] { return button("Rig 1") != nullptr; }))) return;
    press("Rig 1");
    press("Apply rig");
    if (!require(until([&] { return backend.loads == 3; }))) return;
    backend.reply({});
    expect(until([&] { return loaded == 1; }));
  }
};

AudioRigModalTests audioRigModalTests;
}  // namespace
}  // namespace t3k::ui::testbed
