// Superseded model loads
//
// Picking models faster than they download leaves several loads in flight, on
// three workers, and they finish in any order. Only the newest request may
// change the block: a late failure must not drop a newer model, and a late
// success must not dip it, cancel its fade or replace its cached bytes.
//
// Downloads come from a loopback HTTP server that answers when the test says
// so, so every completion order here is chosen, not raced. Audio runs at
// realtime pace and is compared sample by sample with the settled loop of the
// model that should be playing.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if JUCE_WINDOWS
#include <windows.h>
#include <wininet.h>
#endif

namespace {

constexpr int kBlock = 256;
// One second. A settled chain fed a repeating input repeats its output.
constexpr int kLoop = 48000;
// Above what two passes of a settled loop differ by, far below a dip, a
// dropout or another model.
constexpr float kSame = 1e-3f;

// Four plucked bass notes, each faded out before the next.
std::vector<float> makeBassLoop() {
  std::vector<float> loop(kLoop, 0.0f);
  constexpr double notes[] = {41.2, 55.0, 61.74, 73.42};
  constexpr int noteFrames = kLoop / 4;
  for (int n = 0; n < 4; ++n)
    for (int i = 0; i < noteFrames; ++i) {
      const double t = i / kFs;
      const double envelope =
          std::min({1.0, i / 144.0, (noteFrames - i) / 480.0}) * std::exp(-4.0 * t);
      double sample = 0.0;
      for (int harmonic = 1; harmonic <= 8; ++harmonic)
        sample += std::sin(2.0 * kPi * notes[n] * harmonic * t) / harmonic;
      loop[static_cast<size_t>(n * noteFrames + i)] = static_cast<float>(0.2 * envelope * sample);
    }
  return loop;
}

// A device callback loop on its own thread at realtime pace, recording the
// left output.
class LiveAudio {
public:
  explicit LiveAudio(TONE3000Processor& p) : proc(p), thread([this] { run(); }) {}
  ~LiveAudio() {
    stop.store(true);
    thread.join();
  }

  // Callbacks keep arriving, one sample each, so audio still counts as live
  // while a fade makes next to no progress.
  void crawl(bool on) { crawling.store(on); }

  size_t position() {
    std::lock_guard<std::mutex> lock(mutex);
    return out.size();
  }

  // One loop of output, indexed by loop phase, taken after a second to settle.
  std::vector<float> settledLoop() {
    const size_t start = ((position() + kLoop) / kLoop + 1) * kLoop;
    const auto deadline = juce::Time::getMillisecondCounter() + 20000;
    while (position() < start + kLoop) {
      if (juce::Time::getMillisecondCounter() > deadline) {
        ADD_FAILURE() << "audio stopped advancing";
        return std::vector<float>(kLoop);
      }
      juce::Thread::sleep(10);
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto first = out.begin() + static_cast<std::ptrdiff_t>(start);
    return {first, first + kLoop};
  }

  // Largest difference between `loop` and the output from `from` on.
  float difference(size_t from, const std::vector<float>& loop) {
    std::lock_guard<std::mutex> lock(mutex);
    float largest = 0.0f;
    for (size_t i = from; i < out.size(); ++i)
      largest = std::max(largest, std::abs(out[i] - loop[i % kLoop]));
    return largest;
  }

  // How far the output since `from` reaches above both loops, sample by sample.
  float excess(size_t from, const std::vector<float>& a, const std::vector<float>& b) {
    std::lock_guard<std::mutex> lock(mutex);
    float largest = 0.0f;
    for (size_t i = from; i < out.size(); ++i)
      largest = std::max(
          largest, std::abs(out[i]) - std::max(std::abs(a[i % kLoop]), std::abs(b[i % kLoop])));
    return largest;
  }

private:
  void run() {
    const auto loop = makeBassLoop();
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    auto next = std::chrono::steady_clock::now();
    size_t phase = 0;
    while (!stop.load()) {
      const bool slow = crawling.load();
      const int frames = slow ? 1 : kBlock;
      juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 2, frames);
      for (int i = 0; i < frames; ++i, ++phase) {
        view.setSample(0, i, loop[phase % kLoop]);
        view.setSample(1, i, loop[phase % kLoop]);
      }
      proc.processBlock(view, midi);
      {
        std::lock_guard<std::mutex> lock(mutex);
        out.insert(out.end(), view.getReadPointer(0), view.getReadPointer(0) + frames);
      }
      next += slow ? std::chrono::nanoseconds(20'000'000)
                   : std::chrono::nanoseconds(static_cast<long long>(1e9 * kBlock / kFs));
      std::this_thread::sleep_until(next);
    }
  }

  TONE3000Processor& proc;
  std::vector<float> out;
  std::mutex mutex;
  std::atomic<bool> stop{false};
  std::atomic<bool> crawling{false};
  std::thread thread;
};

#if JUCE_WINDOWS
// WinINet queues connections past two per host, and these tests hold three
// downloads open at once. The limit is process-wide, so it is put back.
struct ConnectionLimit {
  ConnectionLimit() {
    DWORD size = sizeof(previous);
    InternetQueryOption(nullptr, INTERNET_OPTION_MAX_CONNS_PER_SERVER, &previous, &size);
    set(8);
  }
  ~ConnectionLimit() { set(previous); }
  static void set(DWORD limit) {
    InternetSetOption(nullptr, INTERNET_OPTION_MAX_CONNS_PER_SERVER, &limit, sizeof(limit));
  }
  DWORD previous = 2;
};
#endif

// Serves GET /<name> on loopback. A request waits until respond() answers it.
// Names starting with "probe" are refused at once unless holdProbes is set.
class HeldServer {
public:
  HeldServer() {
    EXPECT_TRUE(listener.createListener(0, "127.0.0.1"));
    thread = std::thread([this] { acceptRequests(); });
  }
  // Closing the held sockets fails whatever is still downloading.
  ~HeldServer() {
    listener.close();
    thread.join();
  }

  juce::String url(const juce::String& name) const {
    return "http://127.0.0.1:" + juce::String(listener.getBoundPort()) + "/" + name;
  }

  // True once a request for `name` is waiting for its answer.
  bool waiting(const juce::String& name, int timeoutMs = 10000) {
    std::unique_lock<std::mutex> lock(mutex);
    return arrived.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                            [&] { return find(name) != held.end(); });
  }

  void respond(const juce::String& name, int status, const juce::MemoryBlock& body = {}) {
    ASSERT_TRUE(waiting(name)) << "no request for " << name;
    std::unique_ptr<juce::StreamingSocket> socket;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto it = find(name);
      socket = std::move(it->second);
      held.erase(it);
    }
    answer(*socket, status, body);
  }

  std::atomic<bool> holdProbes{false};

private:
  using Request = std::pair<juce::String, std::unique_ptr<juce::StreamingSocket>>;

  std::vector<Request>::iterator find(const juce::String& name) {
    return std::find_if(held.begin(), held.end(),
                        [&](const Request& r) { return r.first == name; });
  }

  static void send(juce::StreamingSocket& socket, const void* data, size_t size) {
    const auto* bytes = static_cast<const char*>(data);
    for (size_t sent = 0; sent < size;) {
      const int n = socket.write(bytes + sent, static_cast<int>(size - sent));
      if (n <= 0)
        return;
      sent += static_cast<size_t>(n);
    }
  }

  static void answer(juce::StreamingSocket& socket, int status, const juce::MemoryBlock& body) {
    const juce::String head = "HTTP/1.1 " + juce::String(status) + " Test\r\nContent-Length: " +
                              juce::String(static_cast<int>(body.getSize())) +
                              "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
    send(socket, head.toRawUTF8(), head.getNumBytesAsUTF8());
    send(socket, body.getData(), body.getSize());
    socket.close();
  }

  void acceptRequests() {
    while (std::unique_ptr<juce::StreamingSocket> socket{listener.waitForNextConnection()}) {
      juce::String request;
      char buffer[1024];
      while (!request.contains("\r\n\r\n") && socket->waitUntilReady(true, 5000) == 1) {
        const int n = socket->read(buffer, static_cast<int>(sizeof(buffer)), false);
        if (n <= 0)
          break;
        request += juce::String(buffer, static_cast<size_t>(n));
      }
      const juce::String name =
          request.fromFirstOccurrenceOf("/", false, false).upToFirstOccurrenceOf(" ", false, false);
      if (name.isEmpty())
        continue;
      if (name.startsWith("probe") && !holdProbes.load()) {
        answer(*socket, 404, {});
        continue;
      }
      std::lock_guard<std::mutex> lock(mutex);
      held.emplace_back(name, std::move(socket));
      arrived.notify_all();
    }
  }

  juce::StreamingSocket listener;
  std::vector<Request> held;
  std::mutex mutex;
  std::condition_variable arrived;
  std::thread thread;
};

juce::MemoryBlock bytesOf(const char* file) {
  juce::MemoryBlock bytes;
  EXPECT_TRUE(testFile(file).loadFileAsData(bytes));
  return bytes;
}

constexpr const char* kAmpB = "a2-am-test-2.nam";
constexpr const char* kAmpC = "a2-amp-cab-test.nam";

// A tone block "amp" playing under live audio, plus three switched-off probe
// blocks that only serve to show which load workers are free.
struct Rig {
#if JUCE_WINDOWS
  ConnectionLimit connectionLimit;  // first, so it outlasts every download
#endif
  ChainTestProcessor proc;
  HeldServer server;  // destroyed before proc, so no download outlives it
  std::unique_ptr<LiveAudio> audio;

  explicit Rig(const juce::ValueTree& amp = makeNamBlockTree("amp", 1, 100)) {
    proc.setPlayConfigDetails(2, 2, kFs, kBlock);
    proc.prepareToPlay(kFs, kBlock);

    juce::ValueTree lane("ChainBlocks");
    lane.appendChild(amp.createCopy(), nullptr);
    for (int i = 0; i < 3; ++i) {
      const juce::String name = "probe" + juce::String(i);
      juce::ValueTree probe = makeIrBlockTree(name, 900 + i, 900 + i);
      probe.setProperty("enabled", false, nullptr);
      probe.setProperty("toneJson",
                        "{\"id\":" + juce::String(900 + i) +
                            ",\"format\":\"ir\",\"models\":[{\"id\":" + juce::String(900 + i) +
                            ",\"name\":\"probe\",\"model_url\":\"" + server.url(name) + "\"}]}",
                        nullptr);
      probe.removeChild(probe.getChildWithName("ModelCache"), nullptr);
      lane.appendChild(probe, nullptr);
    }
    juce::ValueTree snapshot("ChainSnapshot");
    snapshot.appendChild(lane, nullptr);
    proc.restoreFromTree(snapshot);
    EXPECT_TRUE(waitFor([&] {
      return playingNow(activeModel("amp")) && probesFailed() && !proc.isChainEditFadeHeld();
    })) << "rig did not load";
    audio = std::make_unique<LiveAudio>(proc);
  }

  template <typename Condition>
  bool waitFor(Condition&& condition, int timeoutMs = 20000) {
    const auto deadline =
        juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (juce::Time::getMillisecondCounter() < deadline) {
      if (condition())
        return true;
      juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return false;
  }

  juce::var block(const juce::String& id) {
    const juce::var state = proc.getChainState(-1);
    if (const auto* chain = state["chain"].getArray())
      for (const auto& item : *chain)
        if (item["kind"].toString() == "tone" && item["blockId"].toString() == id)
          return item;
    return {};
  }
  int activeModel(const juce::String& id) { return static_cast<int>(block(id)["activeModelId"]); }
  bool loaded() { return static_cast<bool>(block("amp")["loaded"]); }
  bool loading() { return static_cast<bool>(block("amp")["modelLoading"]); }
  bool failed() { return static_cast<bool>(block("amp")["loadFailed"]); }

  bool playingNow(int modelId) {
    return loaded() && !loading() && !failed() && activeModel("amp") == modelId;
  }
  bool waitUntilPlaying(int modelId) {
    return waitFor([&] { return playingNow(modelId) && !proc.isChainEditFadeHeld(); });
  }

  bool probesFailed() {
    for (int i = 0; i < 3; ++i)
      if (!static_cast<bool>(block("probe" + juce::String(i))["loadFailed"]))
        return false;
    return true;
  }

  // Returns once `count` workers have been seen idle at the same time, so a
  // download answered before this call has been dealt with.
  void waitForIdleWorkers(int count) {
    ASSERT_TRUE(waitFor([&] { return probesFailed(); }));
    server.holdProbes.store(true);
    for (int i = 0; i < count; ++i)
      ASSERT_TRUE(proc.retryModelLoad("probe" + std::to_string(i)));
    for (int i = 0; i < count; ++i)
      ASSERT_TRUE(server.waiting("probe" + juce::String(i))) << "a load worker stayed busy";
    for (int i = 0; i < count; ++i)
      server.respond("probe" + juce::String(i), 404);
    server.holdProbes.store(false);
    juce::Thread::sleep(400);  // record what the output does next
  }

  // What picking a model in the block's model list sends.
  void pick(int modelId, const juce::String& name) {
    auto* model = new juce::DynamicObject();
    model->setProperty("id", modelId);
    model->setProperty("name", name);
    model->setProperty("model_url", server.url(name));
    ASSERT_TRUE(proc.switchModel("amp", modelId, juce::var(model)));
  }

  // Picks and returns once the download is under way: a pick replaced before
  // its job starts never downloads at all.
  void download(int modelId, const juce::String& name) {
    pick(modelId, name);
    ASSERT_TRUE(server.waiting(name)) << "no request for " << name;
  }

  // What picking another tone for the block sends.
  void pickTone(int toneId, int modelId, const juce::String& name) {
    ASSERT_TRUE(proc.swapTone(
        "amp", "{\"id\":" + juce::String(toneId) + ",\"title\":\"Tone\",\"format\":\"nam\"," +
                   "\"models\":[{\"id\":" + juce::String(modelId) + ",\"name\":\"" + name +
                   "\",\"model_url\":\"" + server.url(name) + "\"}]}"));
  }
  void swapTone(int toneId, int modelId, const juce::String& name) {
    pickTone(toneId, modelId, name);
    ASSERT_TRUE(server.waiting(name)) << "no request for " << name;
  }

  // The bytes a save would embed for `modelId` of the amp block.
  juce::MemoryBlock savedBytes(int modelId) {
    juce::MemoryBlock data;
    proc.getStateInformation(data);
    const auto state = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4,
                                                     data.getSize() - 4);
    const auto cache = state.getChildWithName("ChainSnapshot")
                           .getChildWithName("ChainBlocks")
                           .getChildWithProperty("id", "amp")
                           .getChildWithName("ModelCache");
    const auto model = cache.getChildWithProperty("modelId", modelId);
    if (const auto* bytes = model.getProperty("data").getBinaryData())
      return *bytes;
    return {};
  }
};

TEST(SupersededLoadTest, LateFailureCannotDropTheNewerModel) {
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  rig.server.respond("b", 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(102));
  const auto newer = rig.audio->settledLoop();

  const size_t mark = rig.audio->position();
  rig.server.respond("a", 500);
  rig.waitForIdleWorkers(3);

  EXPECT_LT(rig.audio->difference(mark, newer), kSame);
  EXPECT_TRUE(rig.loaded());
  EXPECT_FALSE(rig.failed());
}

TEST(SupersededLoadTest, LateSuccessIsInaudibleAndStaysCached) {
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  rig.server.respond("b", 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(102));
  const auto newer = rig.audio->settledLoop();

  const size_t mark = rig.audio->position();
  rig.server.respond("a", 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(3);

  EXPECT_LT(rig.audio->difference(mark, newer), kSame);
  EXPECT_TRUE(rig.playingNow(102));

  // Picking it again needs no second download.
  rig.pick(101, "again");
  EXPECT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_FALSE(rig.server.waiting("again", 200));
}

TEST(SupersededLoadTest, ResultsOvertakenDuringADownloadLeaveTheOldModelPlaying) {
  Rig rig;
  const auto old = rig.audio->settledLoop();
  const size_t mark = rig.audio->position();
  rig.download(101, "a");
  rig.download(102, "b");
  rig.download(103, "c");

  rig.server.respond("a", 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(1);
  EXPECT_LT(rig.audio->difference(mark, old), kSame) << "after a late success";

  rig.server.respond("b", 500);
  rig.waitForIdleWorkers(2);
  EXPECT_LT(rig.audio->difference(mark, old), kSame) << "after a late failure";
  EXPECT_TRUE(rig.loading());
  EXPECT_FALSE(rig.failed());

  rig.server.respond("c", 200, bytesOf(kAmpB));
  EXPECT_TRUE(rig.waitUntilPlaying(103));
}

TEST(SupersededLoadTest, EarlierAttemptAtTheSameModelCannotFailTheLaterOne) {
  Rig rig;
  const auto old = rig.audio->settledLoop();
  const size_t mark = rig.audio->position();
  rig.download(101, "a1");
  rig.download(102, "b");
  rig.download(101, "a2");

  rig.server.respond("a1", 500);
  rig.waitForIdleWorkers(1);
  EXPECT_LT(rig.audio->difference(mark, old), kSame);
  EXPECT_TRUE(rig.loading());
  EXPECT_FALSE(rig.failed());

  rig.server.respond("a2", 200, bytesOf(kAmpC));
  ASSERT_TRUE(rig.waitUntilPlaying(101));
  const auto later = rig.audio->settledLoop();

  const size_t applied = rig.audio->position();
  rig.server.respond("b", 500);
  rig.waitForIdleWorkers(3);
  EXPECT_LT(rig.audio->difference(applied, later), kSame);
  EXPECT_TRUE(rig.playingNow(101));
}

TEST(SupersededLoadTest, LateToneDownloadsCannotReplaceTheNewerTone) {
  // Three tones naming the same model id, each with its own file.
  Rig rig;
  rig.swapTone(2, 201, "t2");
  rig.swapTone(3, 201, "t3");
  rig.swapTone(4, 201, "t4");
  rig.server.respond("t4", 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(201));
  const auto newest = rig.audio->settledLoop();

  const size_t mark = rig.audio->position();
  rig.server.respond("t2", 500);
  rig.server.respond("t3", 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(3);

  EXPECT_LT(rig.audio->difference(mark, newest), kSame);
  EXPECT_TRUE(rig.playingNow(201));
  EXPECT_EQ(rig.savedBytes(201), bytesOf(kAmpB)) << "a late download replaced newer bytes";
}

// `late` arrives while `newest` is still downloading the same model id, then
// `newest` fails. Nothing of `late` may be saved or replayed by the retry.
void expectRetryToDownload(Rig& rig,
                           int modelId,
                           const juce::String& late,
                           const juce::String& newest) {
  rig.server.respond(late, 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(2);
  EXPECT_EQ(rig.savedBytes(modelId).getSize(), 0u);

  rig.server.respond(newest, 500);
  ASSERT_TRUE(rig.waitFor([&] { return rig.failed(); }));
  ASSERT_TRUE(rig.proc.retryModelLoad("amp"));
  ASSERT_TRUE(rig.server.waiting(newest)) << "Retry used the late download";
  rig.server.respond(newest, 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(modelId));
  EXPECT_EQ(rig.savedBytes(modelId), bytesOf(kAmpB));
}

TEST(SupersededLoadTest, LateToneIsNotCachedForTheNewerTone) {
  Rig rig;
  rig.swapTone(2, 201, "t2");
  rig.swapTone(3, 201, "t3");
  expectRetryToDownload(rig, 201, "t2", "t3");
}

TEST(SupersededLoadTest, EarlierAttemptIsNotCachedForTheLaterOne) {
  Rig rig;
  rig.download(101, "a1");
  rig.download(101, "a2");
  expectRetryToDownload(rig, 101, "a1", "a2");
}

TEST(SupersededLoadTest, LateDownloadIsKeptForItsOwnToneOnly) {
  Rig rig;
  rig.download(102, "other");  // of the first tone
  rig.swapTone(2, 201, "first");
  rig.download(202, "second");
  rig.server.respond("other", 200, bytesOf(kAmpC));
  rig.server.respond("second", 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(202));
  rig.server.respond("first", 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(3);

  // The same tone's model is there without a download.
  rig.pick(201, "kept");
  EXPECT_TRUE(rig.waitUntilPlaying(201));
  EXPECT_FALSE(rig.server.waiting("kept", 200));
  // Another tone's is not, even under the same model id.
  rig.pick(102, "own");
  EXPECT_TRUE(rig.server.waiting("own", 2000)) << "used the other tone's file";
}

TEST(SupersededLoadTest, ToneReplacedBeforeItsJobStartsIsNeverDownloaded) {
  Rig rig;
  rig.download(101, "a");  // these three fill the load workers
  rig.download(102, "b");
  rig.download(103, "c");
  rig.pickTone(2, 201, "replaced");
  rig.pickTone(3, 301, "wanted");
  rig.server.respond("a", 500);
  rig.server.respond("b", 500);
  rig.server.respond("c", 500);
  ASSERT_TRUE(rig.server.waiting("wanted"));
  EXPECT_FALSE(rig.server.waiting("replaced", 500));
}

TEST(SupersededLoadTest, UndoneDownloadCannotTakeDownTheRestoredModel) {
  Rig rig;
  rig.download(101, "a");
  ASSERT_TRUE(rig.proc.undoChain());
  ASSERT_TRUE(rig.waitUntilPlaying(100));
  const auto restored = rig.audio->settledLoop();

  const size_t mark = rig.audio->position();
  rig.server.respond("a", 500);
  rig.waitForIdleWorkers(3);

  EXPECT_LT(rig.audio->difference(mark, restored), kSame);
  EXPECT_TRUE(rig.playingNow(100));
}

TEST(SupersededLoadTest, PresetSwitchOutdatesADownloadInFlight) {
  const juce::File presets = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("t3k-superseded-" + juce::Uuid().toString());
  {
    Rig rig;
    rig.proc.setPresetStoreForTesting(presets);
    const juce::String preset = rig.proc.savePreset("start")["id"].toString();
    ASSERT_TRUE(preset.isNotEmpty());

    rig.download(101, "a");
    // Staged: the preset's engine is built aside and installed directly.
    ASSERT_TRUE(rig.proc.loadPreset(preset));
    ASSERT_TRUE(rig.waitUntilPlaying(100));
    const auto restored = rig.audio->settledLoop();

    const size_t mark = rig.audio->position();
    rig.server.respond("a", 500);
    rig.waitForIdleWorkers(3);

    EXPECT_LT(rig.audio->difference(mark, restored), kSame);
    EXPECT_TRUE(rig.playingNow(100));
  }
  presets.deleteRecursively();
}

TEST(SupersededLoadTest, LateSuccessCannotCancelTheNewerFade) {
  Rig rig(makeIrBlockTree("amp", 1, 100));
  const auto old = rig.audio->settledLoop();
  rig.download(101, "a");
  rig.download(102, "b");

  // Fades all but stop, so a finished load waits out its deadline. A late load
  // that armed a fade of its own would get there first and release the newer
  // load's fade.
  const size_t mark = rig.audio->position();
  rig.audio->crawl(true);
  rig.server.respond("a", 200, bytesOf("cab-ir-test-2.wav"));
  juce::Thread::sleep(120);
  rig.server.respond("b", 200, bytesOf("cab-ir-test.wav"));
  juce::Thread::sleep(500);
  rig.audio->crawl(false);
  ASSERT_TRUE(rig.waitUntilPlaying(102));
  const auto newer = rig.audio->settledLoop();

  // A wet mute only scales a cab down. Reaching above both means the much
  // hotter dry input came through.
  float loudest = 0.0f;
  for (size_t i = 0; i < newer.size(); ++i)
    loudest = std::max({loudest, std::abs(old[i]), std::abs(newer[i])});
  EXPECT_LT(rig.audio->excess(mark, old, newer), 0.25f * loudest);
}

TEST(SupersededLoadTest, NewestFailureStillShowsRetry) {
  Rig rig;
  rig.pick(101, "a");
  rig.server.respond("a", 500);
  ASSERT_TRUE(rig.waitFor([&] { return rig.failed(); }));
  EXPECT_FALSE(rig.loaded());
  ASSERT_TRUE(rig.proc.retryModelLoad("amp"));
  rig.server.respond("a", 200, bytesOf(kAmpC));
  ASSERT_TRUE(rig.waitUntilPlaying(101));

  // The newest pick fails while an older one is still on its way.
  rig.download(102, "b");
  rig.download(103, "c");
  rig.server.respond("c", 500);
  ASSERT_TRUE(rig.waitFor([&] { return rig.failed(); }));
  rig.server.respond("b", 200, bytesOf(kAmpB));
  rig.waitForIdleWorkers(3);
  EXPECT_TRUE(rig.failed());
  EXPECT_FALSE(rig.loaded());

  ASSERT_TRUE(rig.proc.retryModelLoad("amp"));
  rig.server.respond("c", 200, bytesOf(kAmpB));
  EXPECT_TRUE(rig.waitUntilPlaying(103));
}

}  // namespace
