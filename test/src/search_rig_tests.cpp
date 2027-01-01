// Search rig tests (Advanced Search by Audio)
//
// loadSearchRig replaces the whole rig with a serial mono chain of up to
// three online tones, all or nothing (see ProcessorPresets.cpp). These pin
// the contract through the real processor:
//
//   - a successful load lands every tone in order, loaded, in mono mode,
//     keeps the faceplate parameters, and one undo brings the old rig back,
//   - every failure (bad request, stale revision, failed download, a model
//     that doesn't build, an off-rate capture) leaves the rig untouched,
//   - a rig edit, cancel, host reset or processor teardown while models
//     download drops the load without touching the rig.
//
// No network: the processor's test fetcher serves the assets in test/files
// by URL (the URLs themselves are synthetic).
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <thread>

namespace {

// Model bytes by URL; a URL it doesn't know fails like a dead link. With
// `hold` set, every fetch blocks until it is cleared (or a 10 s guard).
struct FakeCatalog {
  std::map<juce::String, std::vector<uint8_t>> models;
  std::atomic<int> fetches{0};
  std::atomic<bool> hold{false};
  std::atomic<bool> inFetch{false};

  bool waitForFetch() const {
    const auto deadline = juce::Time::getMillisecondCounter() + 2000;
    while (!inFetch.load() && juce::Time::getMillisecondCounter() < deadline)
      juce::Thread::sleep(5);
    return inFetch.load();
  }

  void serveFile(const juce::String& url, const char* fileName) {
    juce::MemoryBlock bytes;
    EXPECT_TRUE(testFile(fileName).loadFileAsData(bytes));
    const auto* data = static_cast<const uint8_t*>(bytes.getData());
    models[url].assign(data, data + bytes.getSize());
  }
  void serveBytes(const juce::String& url, const juce::String& text) {
    models[url].assign(text.toRawUTF8(), text.toRawUTF8() + text.getNumBytesAsUTF8());
  }
};

TONE3000Processor::ModelFetcher fetcherFor(const std::shared_ptr<FakeCatalog>& catalog) {
  // A cancelled load can still be returning from a fetch.
  return [catalog](const juce::String& url) -> std::vector<uint8_t> {
    catalog->fetches.fetch_add(1);
    catalog->inFetch.store(true);
    const auto guard = juce::Time::getMillisecondCounter() + 10000;
    while (catalog->hold.load() && juce::Time::getMillisecondCounter() < guard)
      juce::Thread::sleep(5);
    catalog->inFetch.store(false);
    const auto it = catalog->models.find(url);
    return it != catalog->models.end() ? it->second : std::vector<uint8_t>{};
  };
}

juce::String toneJson(int toneId, const char* format, int modelId, const juce::String& url,
                      const juce::String& title, const juce::String& gear = {}) {
  juce::DynamicObject::Ptr model = new juce::DynamicObject();
  model->setProperty("id", modelId);
  model->setProperty("name", title + " model");
  model->setProperty("model_url", url);
  // A second catalog model, which the rig must not load (first model wins).
  juce::DynamicObject::Ptr other = new juce::DynamicObject();
  other->setProperty("id", modelId + 1000);
  other->setProperty("name", "other");
  other->setProperty("model_url", url + "?other");

  juce::DynamicObject::Ptr tone = new juce::DynamicObject();
  tone->setProperty("id", toneId);
  tone->setProperty("title", title);
  tone->setProperty("format", format);
  if (gear.isNotEmpty())
    tone->setProperty("gear", gear);
  tone->setProperty("models", juce::Array<juce::var>{juce::var(model.get()), juce::var(other.get())});
  return juce::JSON::toString(juce::var(tone.get()));
}

const juce::String kAmpUrl = "https://search-rig.test.invalid/amp.nam";
const juce::String kCabUrl = "https://search-rig.test.invalid/cab.wav";
const juce::String kVerbUrl = "https://search-rig.test.invalid/verb.wav";

juce::StringArray threeToneRig() {
  return {toneJson(501, "nam", 9001, kAmpUrl, "Search Amp"),
          toneJson(502, "ir", 9002, kCabUrl, "Search Cab", "cab"),
          toneJson(503, "ir", 9003, kVerbUrl, "Search Verb", "space")};
}

std::shared_ptr<FakeCatalog> fullCatalog() {
  auto catalog = std::make_shared<FakeCatalog>();
  catalog->serveFile(kAmpUrl, "a2-amp-test.nam");
  catalog->serveFile(kCabUrl, "cab-ir-test.wav");
  catalog->serveFile(kVerbUrl, "reverb-ir-mono-test.wav");
  return catalog;
}

void pumpMessages(int ms = 10) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

// The single answer of one loadSearchRig call.
struct Answer {
  std::shared_ptr<int> calls = std::make_shared<int>(0);
  std::shared_ptr<std::optional<juce::String>> error =
      std::make_shared<std::optional<juce::String>>();

  std::function<void(juce::String)> callback() {
    return [calls = calls, error = error](juce::String e) {
      ++*calls;
      *error = std::move(e);
    };
  }
  bool wait(int timeoutMs = 20000) {
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (!error->has_value() && juce::Time::getMillisecondCounter() < deadline)
      pumpMessages();
    return error->has_value();
  }
  juce::String text() const { return error->value_or("<no answer>"); }
};

int revisionOf(TONE3000Processor& proc) {
  return static_cast<int>(proc.getChainState(-1)["revision"]);
}

std::vector<int> toneIdsOf(const juce::var& state, const char* lane = "chain") {
  std::vector<int> ids;
  if (const auto* items = state[lane].getArray())
    for (const auto& item : *items)
      if (item["kind"].toString() == "tone")
        ids.push_back(static_cast<int>(item["tone"]["id"]));
  return ids;
}

const juce::var* toneItem(const juce::var& state, int toneId) {
  if (const auto* items = state["chain"].getArray())
    for (const auto& item : *items)
      if (item["kind"].toString() == "tone" && static_cast<int>(item["tone"]["id"]) == toneId)
        return &item;
  return nullptr;
}

// A loaded mono amp + cab rig, as a restored project (history empty).
void seedMonoRig(ChainTestProcessor& proc) {
  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("old-amp", 1, 100), nullptr);
  lane.appendChild(makeIrBlockTree("old-cab", 2, 101), nullptr);
  state.appendChild(lane, nullptr);
  proc.restoreFromTree(state);
  ASSERT_TRUE(waitForChainLoaded(proc));
}

struct SearchRigTest : ::testing::Test {
  ChainTestProcessor proc;
  void SetUp() override {
    proc.setPlayConfigDetails(2, 2, kFs, 512);
    proc.prepareToPlay(kFs, 512);
  }
  // The rig as block ids per lane, for untouched-ness checks.
  juce::String rigFingerprint() {
    const juce::var state = proc.getChainState(-1);
    juce::String out = static_cast<bool>(state["stereoEnabled"]) ? "stereo|" : "mono|";
    for (const char* lane : {"chainHead", "chain", "chainRight", "chainTail"})
      out << lane << ":" << juce::String(laneOf(state, lane).size()) << "="
          << [&] {
               juce::String ids;
               for (const auto& id : laneOf(state, lane))
                 ids << juce::String(id) << ",";
               return ids;
             }()
          << "|";
    return out;
  }
  void expectRigUntouched(const juce::String& before, bool canUndoBefore) {
    EXPECT_EQ(rigFingerprint(), before);
    EXPECT_EQ(static_cast<bool>(proc.getChainState(-1)["canUndo"]), canUndoBefore);
    EXPECT_TRUE(waitForChainLoaded(proc, 2000)) << "the old rig should still be loaded";
    EXPECT_FALSE(proc.isSearchRigPending());
  }
};

TEST_F(SearchRigTest, ReplacesStereoRigWithSerialMonoChainAndOneUndoRestoresIt) {
  seedStereoChains(proc, {"left-a"}, {"right-a"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  const juce::String before = rigFingerprint();
  ASSERT_TRUE(before.startsWith("stereo"));

  auto* outputLevel = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(outputLevel, nullptr);
  outputLevel->setValueNotifyingHost(0.3f);

  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));
  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  // Never answered inside the call, and the rig is untouched until ready.
  EXPECT_EQ(*answer.calls, 0);
  EXPECT_EQ(rigFingerprint(), before);
  // A faceplate move while loading bumps the revision but is no rig change.
  outputLevel->setValueNotifyingHost(0.35f);

  ASSERT_TRUE(answer.wait());
  EXPECT_EQ(answer.text(), "");
  ASSERT_TRUE(waitForChainLoaded(proc));

  const juce::var state = proc.getChainState(-1);
  EXPECT_FALSE(static_cast<bool>(state["stereoEnabled"]));
  EXPECT_EQ(toneIdsOf(state), (std::vector<int>{501, 502, 503}));
  EXPECT_TRUE(toneIdsOf(state, "chainRight").empty());
  EXPECT_FALSE(state.hasProperty("branch"));
  EXPECT_FALSE(state.hasProperty("merge"));
  // Each block loaded its tone's first model, never the second.
  for (const int toneId : {501, 502, 503}) {
    const juce::var* item = toneItem(state, toneId);
    ASSERT_NE(item, nullptr);
    EXPECT_TRUE(static_cast<bool>((*item)["loaded"]));
    EXPECT_EQ(static_cast<int>((*item)["activeModelId"]), 8500 + toneId);
  }
  // Fresh-block defaults: a cab plays fully wet, a reverb half (loadTone's rule).
  EXPECT_FLOAT_EQ(static_cast<float>((*toneItem(state, 502))["params"]["mix"]), 1.0f);
  if (static_cast<bool>((*toneItem(state, 503))["irLong"]))
    EXPECT_FLOAT_EQ(static_cast<float>((*toneItem(state, 503))["params"]["mix"]), 0.5f);
  // Global controls are left alone.
  EXPECT_NEAR(outputLevel->getValue(), 0.35f, 1e-4f);
  EXPECT_EQ(*answer.calls, 1);

  // One undo step: the stereo rig is back, loaded without any fetch.
  const int fetchesAfterLoad = catalog->fetches.load();
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(rigFingerprint(), before);
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["canUndo"]));
  EXPECT_EQ(catalog->fetches.load(), fetchesAfterLoad);
  EXPECT_NEAR(outputLevel->getValue(), 0.35f, 1e-4f);

  // The fake catalog serves only the initial search. Ordinary model loads
  // cannot resolve the synthetic URLs, so both directions need cached bytes.
  for (int pass = 0; pass < 2; ++pass) {
    ASSERT_TRUE(proc.redoChain());
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), (std::vector<int>{501, 502, 503}));
    ASSERT_TRUE(proc.undoChain());
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(rigFingerprint(), before);
  }
}

TEST_F(SearchRigTest, StereoToMonoInstallsTwoVoiceNamWithoutRebuildingUnderMute) {
  proc.setSearchRigFetcherForTesting(fetcherFor(fullCatalog()));
  for (const bool spreadPre : {false, true}) {
    SCOPED_TRACE(spreadPre);
    seedStereoChains(proc, {"left-a"}, {"right-a"});
    ASSERT_TRUE(waitForChainLoaded(proc));
    if (spreadPre)
      proc.setSpreadPre(true);
    else
      proc.setInputMode(TONE3000Processor::InputMode::DualMono);

    Answer answer;
    proc.loadSearchRig({threeToneRig()[0]}, revisionOf(proc), answer.callback());
    ASSERT_TRUE(answer.wait());
    ASSERT_EQ(answer.text(), "");
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
    const auto state = proc.getChainState(-1);
    const auto* amp = toneItem(state, 501);
    ASSERT_NE(amp, nullptr);
    EXPECT_EQ(proc.namEngineVoiceCount((*amp)["blockId"].toString().toStdString()), 2);
  }
}

TEST_F(SearchRigTest, ChangedTargetVoiceCountLeavesCurrentRigPlaying) {
  seedStereoChains(proc, {"left-a"}, {"right-a"});
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto before = rigFingerprint();
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));
  Answer answer;
  proc.loadSearchRig({threeToneRig()[0]}, revisionOf(proc), answer.callback());
  ASSERT_TRUE(catalog->waitForFetch());
  proc.setInputMode(TONE3000Processor::InputMode::DualMono);
  catalog->hold.store(false);

  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("changed")) << answer.text();
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, HostResetOnProgramChangeCannotCancelAnInstalledRig) {
  struct ResetOnChange final : juce::AudioProcessorListener {
    bool reset = false;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor* processor,
                               const juce::AudioProcessorListener::ChangeDetails& details) override {
      if (details.programChanged && !reset) {
        reset = true;
        processor->releaseResources();
      }
    }
  } listener;
  proc.setSearchRigFetcherForTesting(fetcherFor(fullCatalog()));
  proc.addListener(&listener);
  Answer answer;
  proc.loadSearchRig({threeToneRig()[1]}, revisionOf(proc), answer.callback());
  const bool answered = answer.wait();
  proc.removeListener(&listener);
  ASSERT_TRUE(answered);
  EXPECT_TRUE(listener.reset);
  EXPECT_EQ(answer.text(), "");
  EXPECT_EQ(*answer.calls, 1);
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), std::vector<int>{502});
}

TEST_F(SearchRigTest, SingleToneRigPlaysAudio) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));
  Answer answer;
  proc.loadSearchRig({toneJson(501, "nam", 9001, kAmpUrl, "Search Amp")}, revisionOf(proc),
                     answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_EQ(answer.text(), "");
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), std::vector<int>{501});

  const auto [left, right] = processStereo(proc, makeSine(48000, 220.0, 0.25f));
  float peak = 0.0f;
  for (size_t i = 24000; i < left.size(); ++i)
    peak = std::max(peak, std::abs(left[i]));
  EXPECT_GT(peak, 1e-3f) << "the search rig should be audibly processing";
}

TEST_F(SearchRigTest, FailedDownloadLeavesRigUntouched) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  catalog->models.erase(kCabUrl);  // dead link mid-rig
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("Search Cab")) << answer.text();
  expectRigUntouched(before, false);
  EXPECT_EQ(catalog->fetches.load(), 2);  // stopped at the failure
}

TEST_F(SearchRigTest, ModelThatDoesNotBuildLeavesRigUntouched) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  catalog->serveBytes(kAmpUrl, "{\"not\": \"a model\"}");
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("Search Amp")) << answer.text();
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, OffRateCaptureIsRejected) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  // The same capture, declared at 44.1 kHz.
  const juce::String nam = testFile("a2-amp-test.nam").loadFileAsString();
  ASSERT_TRUE(nam.contains("\"sample_rate\": 48000"));
  catalog->serveBytes(kAmpUrl, nam.replace("\"sample_rate\": 48000", "\"sample_rate\": 44100"));
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("44.1 kHz")) << answer.text();
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, StaleRevisionIsRejectedWithoutFetching) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc) - 1, answer.callback());
  EXPECT_EQ(*answer.calls, 0);  // later, not inside the call
  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("changed")) << answer.text();
  EXPECT_EQ(catalog->fetches.load(), 0);
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, SettledFaceplateEditWhileResolvingCatalogKeepsApproval) {
  seedMonoRig(proc);
  proc.setSearchRigFetcherForTesting(fetcherFor(fullCatalog()));
  const int revision = revisionOf(proc);
  const auto approval = proc.approveSearchRig(revision);
  auto* output = proc.parameters.getParameter("outputLevel");
  ASSERT_NE(output, nullptr);
  const float value = output->getValue() < 0.5f ? 0.65f : 0.35f;
  output->setValueNotifyingHost(value);
  pumpMessages(450);
  ASSERT_NE(revisionOf(proc), revision);

  Answer answer;
  proc.loadSearchRig({threeToneRig()[1]}, approval, answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_EQ(answer.text(), "");
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), std::vector<int>{502});
  EXPECT_NEAR(output->getValue(), value, 1e-4f);
}

TEST_F(SearchRigTest, MixEditWhileResolvingCatalogInvalidatesApprovalBeforeFetching) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  const int revision = revisionOf(proc);
  const auto approval = proc.approveSearchRig(revision);
  ASSERT_TRUE(proc.setBlockParam("old-cab", "mix", 0.25));
  ASSERT_EQ(revisionOf(proc), revision);  // the drag has not settled yet

  Answer answer;
  proc.loadSearchRig(threeToneRig(), approval, answer.callback());
  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("changed")) << answer.text();
  EXPECT_EQ(catalog->fetches.load(), 0);
  const auto state = proc.getChainState(-1);
  const auto* cab = toneItem(state, 2);
  ASSERT_NE(cab, nullptr);
  EXPECT_FLOAT_EQ(static_cast<float>((*cab)["params"]["mix"]), 0.25f);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.undoChain());
}

TEST_F(SearchRigTest, HostResetWhileResolvingCatalogRequiresFreshApproval) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));
  const auto before = rigFingerprint();
  const int revision = revisionOf(proc);
  const auto approval = proc.approveSearchRig(revision);
  ASSERT_FALSE(proc.isSearchRigPending());
  proc.releaseResources();
  ASSERT_EQ(revisionOf(proc), revision);

  Answer stale;
  proc.loadSearchRig(threeToneRig(), approval, stale.callback());
  ASSERT_TRUE(stale.wait());
  EXPECT_TRUE(stale.text().contains("changed")) << stale.text();
  EXPECT_EQ(catalog->fetches.load(), 0);
  expectRigUntouched(before, false);

  proc.prepareToPlay(kFs, 512);
  Answer retry;
  const auto fresh = proc.approveSearchRig(revisionOf(proc));
  proc.loadSearchRig({threeToneRig()[1]}, fresh, retry.callback());
  ASSERT_TRUE(retry.wait());
  EXPECT_EQ(retry.text(), "");
  EXPECT_EQ(catalog->fetches.load(), 1);
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), std::vector<int>{502});
}

TEST_F(SearchRigTest, InvalidRequestsAreRejectedWithoutFetching) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  juce::StringArray four = threeToneRig();
  four.add(toneJson(504, "ir", 9004, kCabUrl, "Fourth"));
  const juce::String localTone =
      "{\"id\":7,\"title\":\"Dropped\",\"format\":\"nam\",\"local\":true,\"models\":[{\"id\":70,"
      "\"name\":\"x\",\"model_url\":\"file:///tmp/x.nam\"}]}";

  const std::vector<juce::StringArray> requests = {
      {},
      four,
      {"not json"},
      {"{\"id\":8,\"title\":\"Empty\",\"format\":\"nam\",\"models\":[]}"},
      {localTone},
      {toneJson(9, "ir", 90, "file:///tmp/cab.wav", "File URL")},
      {toneJson(501, "nam", 9001, kAmpUrl, "Search Amp"), "not json"},
  };
  for (const auto& request : requests) {
    Answer answer;
    proc.loadSearchRig(request, revisionOf(proc), answer.callback());
    ASSERT_TRUE(answer.wait());
    EXPECT_TRUE(answer.text().isNotEmpty()) << request.joinIntoString(" / ");
  }
  EXPECT_EQ(catalog->fetches.load(), 0);
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, RigEditWhileLoadingWins) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  // The user mutes the cab while the search rig downloads.
  ASSERT_TRUE(proc.setBlockParam("old-cab", "enabled", 0.0));
  const juce::String edited = rigFingerprint();
  catalog->hold.store(false);

  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("changed")) << answer.text();
  EXPECT_EQ(rigFingerprint(), edited);
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), (std::vector<int>{1, 2}));
  // The edit itself stays the only undo step.
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.undoChain());
}

TEST_F(SearchRigTest, MixEditBeforeDeferredRevisionBumpWins) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  const int approved = revisionOf(proc);
  proc.loadSearchRig({threeToneRig()[1]}, approved, answer.callback());
  ASSERT_TRUE(catalog->waitForFetch());
  ASSERT_TRUE(proc.setBlockParam("old-cab", "mix", 0.25));
  EXPECT_EQ(revisionOf(proc), approved);
  catalog->hold.store(false);

  ASSERT_TRUE(answer.wait());
  EXPECT_TRUE(answer.text().contains("changed")) << answer.text();
  const auto state = proc.getChainState(-1);
  const auto* cab = toneItem(state, 2);
  ASSERT_NE(cab, nullptr);
  EXPECT_FLOAT_EQ(static_cast<float>((*cab)["params"]["mix"]), 0.25f);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.undoChain());
}

TEST_F(SearchRigTest, PresetLoadOrUndoWhileLoadingCancels) {
  seedMonoRig(proc);
  ASSERT_TRUE(proc.setBlockParam("old-cab", "enabled", 0.0));  // something to undo
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer answer;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), answer.callback());
  ASSERT_TRUE(proc.undoChain());  // a new chain owner
  ASSERT_TRUE(answer.wait(2000)) << "the undo should answer the pending load at once";
  EXPECT_TRUE(answer.text().isNotEmpty());
  catalog->hold.store(false);
  pumpMessages(300);
  EXPECT_EQ(*answer.calls, 1);
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), (std::vector<int>{1, 2}));
}

TEST_F(SearchRigTest, CancelledDownloadsCannotHoldSettingsUndoMuted) {
  seedMonoRig(proc);
  ASSERT_TRUE(proc.setBlockParam("old-cab", "enabled", 0.0));
  auto started = std::make_shared<juce::WaitableEvent>();
  auto release = std::make_shared<juce::WaitableEvent>(true);
  const juce::ScopeGuard unblock{[&] { release->signal(); }};
  proc.setSearchRigFetcherForTesting([started, release](const juce::String&) {
    started->signal();
    release->wait(10000);
    return std::vector<uint8_t>{};
  });
  for (int i = 0; i < 3; ++i) {
    Answer answer;
    proc.loadSearchRig({threeToneRig()[1]}, revisionOf(proc), answer.callback());
    // Fill both download slots. On a shared three-worker pool the third
    // fetch would also start, leaving no worker to release the mute.
    if (i < 2) {
      ASSERT_TRUE(started->wait(2000));
    } else {
      started->wait(100);
    }
    proc.cancelSearchRig();
    ASSERT_TRUE(answer.wait(2000));
    ASSERT_EQ(answer.text(), "Cancelled.");
  }

  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(waitForChainLoaded(proc, 1000));
  EXPECT_FALSE(proc.getLastChainEditMute().waitedOnLoads);
  const auto audio = processStereo(proc, makeSine(8192, 220.0, 0.25f));
  EXPECT_TRUE(std::any_of(audio.first.begin() + 4096, audio.first.end(),
                          [](float x) { return std::abs(x) > 1e-4f; }));
}

TEST_F(SearchRigTest, CancelAndHostResetDropThePendingLoad) {
  seedMonoRig(proc);
  const juce::String before = rigFingerprint();
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer cancelled;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), cancelled.callback());
  EXPECT_TRUE(proc.isSearchRigPending());
  proc.cancelSearchRig();
  ASSERT_TRUE(cancelled.wait(2000));
  EXPECT_EQ(cancelled.text(), "Cancelled.");

  Answer reset;
  proc.loadSearchRig(threeToneRig(), revisionOf(proc), reset.callback());
  proc.releaseResources();
  ASSERT_TRUE(reset.wait(2000));
  EXPECT_TRUE(reset.text().isNotEmpty());

  // Let the parked downloads finish: neither may apply or answer again.
  catalog->hold.store(false);
  pumpMessages(500);
  EXPECT_EQ(*cancelled.calls, 1);
  EXPECT_EQ(*reset.calls, 1);
  proc.prepareToPlay(kFs, 512);
  expectRigUntouched(before, false);
}

TEST_F(SearchRigTest, NewerLoadSupersedesOneStillLoading) {
  seedMonoRig(proc);
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  proc.setSearchRigFetcherForTesting(fetcherFor(catalog));

  Answer first, second;
  const int revision = revisionOf(proc);
  proc.loadSearchRig(threeToneRig(), revision, first.callback());
  proc.loadSearchRig({toneJson(502, "ir", 9002, kCabUrl, "Search Cab", "cab")}, revision,
                     second.callback());
  ASSERT_TRUE(first.wait(2000));
  EXPECT_TRUE(first.text().isNotEmpty());
  catalog->hold.store(false);
  ASSERT_TRUE(second.wait());
  EXPECT_EQ(second.text(), "");
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(toneIdsOf(proc.getChainState(-1)), std::vector<int>{502});
  pumpMessages(300);
  EXPECT_EQ(*first.calls, 1);
}

TEST(SearchRigLifecycleTest, ProcessorDestroyedWhileDownloading) {
  auto catalog = fullCatalog();
  catalog->hold.store(true);
  Answer answer;
  auto proc = std::make_unique<ChainTestProcessor>();
  proc->setSearchRigFetcherForTesting(fetcherFor(catalog));
  proc->loadSearchRig(threeToneRig(), revisionOf(*proc), answer.callback());
  ASSERT_TRUE(catalog->waitForFetch());
  // Release the blocked fetch from another thread. Destruction must wait
  // for it and leave no processor callback for the message loop to run.
  std::thread unblock([catalog] {
    juce::Thread::sleep(100);
    catalog->hold.store(false);
  });
  proc.reset();
  EXPECT_FALSE(catalog->inFetch.load());
  unblock.join();
  pumpMessages(100);
  EXPECT_EQ(*answer.calls, 0);
}

}  // namespace
