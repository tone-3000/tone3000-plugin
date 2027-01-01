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

  // Requests for `name` still waiting for their answer.
  size_t count(const juce::String& name) {
    std::lock_guard<std::mutex> lock(mutex);
    return static_cast<size_t>(
        std::count_if(held.begin(), held.end(), [&](const Request& r) { return r.first == name; }));
  }

  void respond(const juce::String& name, int status, const juce::MemoryBlock& body = {}) {
    if (const auto socket = take(name))
      answer(*socket, status, body);
  }

  // A 200 with these extra `headers` and the first `sent` bytes of `body`, after
  // which the connection ends.
  void sendAndClose(const juce::String& name,
                    const juce::String& headers,
                    const juce::MemoryBlock& body,
                    size_t sent) {
    if (const auto socket = take(name)) {
      const juce::String head = "HTTP/1.1 200 Test\r\nConnection: close\r\n" + headers + "\r\n";
      send(*socket, head.toRawUTF8(), head.getNumBytesAsUTF8());
      send(*socket, body.getData(), sent);
      socket->close();
    }
  }

  // Half of `body`, as a dropped connection leaves it, announced whole or not.
  void cutOff(const juce::String& name, const juce::MemoryBlock& body, bool announceLength) {
    juce::String headers;
    if (announceLength)
      headers << "Content-Length: " << static_cast<int>(body.getSize()) << "\r\n";
    sendAndClose(name, headers, body, body.getSize() / 2);
  }

  std::atomic<bool> holdProbes{false};

private:
  using Request = std::pair<juce::String, std::unique_ptr<juce::StreamingSocket>>;

  std::vector<Request>::iterator find(const juce::String& name) {
    return std::find_if(held.begin(), held.end(),
                        [&](const Request& r) { return r.first == name; });
  }

  // The oldest waiting request for `name`, once there is one.
  std::unique_ptr<juce::StreamingSocket> take(const juce::String& name) {
    if (!waiting(name)) {
      ADD_FAILURE() << "no request for " << name;
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto it = find(name);
    auto socket = std::move(it->second);
    held.erase(it);
    return socket;
  }

  // Reading the request left the socket non-blocking, so a write takes only what
  // the send buffer has room for: less than a model on macOS.
  static void send(juce::StreamingSocket& socket, const void* data, size_t size) {
    const auto* bytes = static_cast<const char*>(data);
    for (size_t sent = 0; sent < size;) {
      if (socket.waitUntilReady(false, 5000) != 1)
        return;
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

// A response whose Content-Length counts compressed bytes, for a load that ends
// up with `body`. macOS unpacks it on the way, so it has to be really packed
// there. WinINet and curl hand over the bytes as sent.
struct CompressedReply {
  explicit CompressedReply(const juce::MemoryBlock& body) {
#if JUCE_MAC
    juce::MemoryOutputStream packed(sent, false);
    juce::GZIPCompressorOutputStream(packed, -1,
                                     juce::GZIPCompressorOutputStream::windowBitsGZIP)
        .write(body.getData(), body.getSize());
    packed.flush();
    headers = "Content-Encoding: gzip\r\nContent-Length: " +
              juce::String(static_cast<int>(sent.getSize())) + "\r\n";
#else
    sent = body;
    headers = "Content-Encoding: br\r\nContent-Length: " +
              juce::String(static_cast<int>(body.getSize()) + 100) + "\r\n";
#endif
  }
  juce::String headers;
  juce::MemoryBlock sent;
};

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

  // Picks a model whose download fails, then presses Retry: the block now has
  // no engine and is loading `name`.
  void retryAfterFailure(int modelId, const juce::String& name) {
    download(modelId, name);
    server.respond(name, 500);
    ASSERT_TRUE(waitFor([&] { return failed(); }));
    ASSERT_TRUE(proc.retryModelLoad("amp"));
    ASSERT_TRUE(server.waiting(name)) << "no request for " << name;
  }

  // What picking another tone for the block sends.
  void pickTone(int toneId,
                int modelId,
                const juce::String& name,
                const juce::String& format = "nam") {
    ASSERT_TRUE(proc.swapTone(
        "amp", "{\"id\":" + juce::String(toneId) + ",\"title\":\"Tone\",\"format\":\"" + format +
                   "\",\"models\":[{\"id\":" + juce::String(modelId) + ",\"name\":\"" + name +
                   "\",\"model_url\":\"" + server.url(name) + "\"}]}"));
  }
  void swapTone(int toneId,
                int modelId,
                const juce::String& name,
                const juce::String& format = "nam") {
    pickTone(toneId, modelId, name, format);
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

TEST(SupersededLoadTest, UndoKeepsTheDownloadAlreadyRunning) {
  Rig rig;
  rig.retryAfterFailure(101, "a");
  // An unrelated edit, undone while the model is still coming down.
  ASSERT_TRUE(rig.proc.setBlockParam("amp", "inputGain", 0.6));
  ASSERT_TRUE(rig.proc.undoChain());
  juce::Thread::sleep(500);
  EXPECT_EQ(rig.server.count("a"), 1u) << "Undo started the download again";

  // The one running load still owns the block, so its failure shows.
  rig.server.respond("a", 500);
  EXPECT_TRUE(rig.waitFor([&] { return rig.failed(); }));
  EXPECT_FALSE(rig.server.waiting("a", 500)) << "Undo queued a second load";
}

TEST(SupersededLoadTest, UndoToAnotherUrlForTheSameModelLoadsThatUrl) {
  for (const bool keepPlaying : {false, true}) {
    SCOPED_TRACE(keepPlaying);
    Rig rig;
    if (keepPlaying)
      rig.download(101, "a1");
    else
      rig.retryAfterFailure(101, "a1");
    rig.download(101, "a2");
    ASSERT_EQ(rig.loaded(), keepPlaying);
    ASSERT_TRUE(rig.proc.undoChain());  // back to a1: same id, another source
    rig.server.respond("a2", 200, bytesOf(kAmpC));
    rig.server.respond("a1", 200, bytesOf(kAmpB));
    ASSERT_TRUE(rig.waitUntilPlaying(101));
    EXPECT_EQ(rig.savedBytes(101), bytesOf(kAmpB));
  }
}

TEST(SupersededLoadTest, UndoPrefersItsRunningUrlOverALateCacheEntry) {
  Rig rig;
  rig.download(101, "a1");
  rig.download(101, "a2");
  rig.download(102, "b");
  rig.server.respond("a1", 200, bytesOf(kAmpC));
  rig.waitForIdleWorkers(1);  // a1 has had a chance to cache its bytes
  ASSERT_TRUE(rig.proc.undoChain());  // back to a2
  rig.server.respond("b", 500);
  rig.server.respond("a2", 200, bytesOf(kAmpB));
  ASSERT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_EQ(rig.savedBytes(101), bytesOf(kAmpB));
}

TEST(SupersededLoadTest, SameUrlPickedAgainJoinsItsDownload) {
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  rig.pick(101, "a");  // back to A while A is still coming down
  juce::Thread::sleep(500);
  EXPECT_EQ(rig.server.count("a"), 1u) << "the same URL was requested twice";
  rig.server.respond("a", 200, bytesOf(kAmpC));
  EXPECT_TRUE(rig.waitUntilPlaying(101));
}

TEST(SupersededLoadTest, QueuedPickOfARunningUrlDoesNotDownloadItAgain) {
  Rig rig;
  rig.download(101, "a");  // these three fill the load workers
  rig.download(102, "b");
  rig.download(103, "c");
  rig.pick(101, "a");  // waits for a worker until "a" has arrived
  rig.server.respond("a", 200, bytesOf(kAmpC));
  EXPECT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_EQ(rig.server.count("a"), 0u) << "downloaded again after it had arrived";
}

TEST(SupersededLoadTest, SlowFirstByteIsWaitedForNotDownloadedTwice) {
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  juce::Thread::sleep(2500);  // "a" has sent nothing yet
  rig.pick(101, "a");
  juce::Thread::sleep(500);
  EXPECT_EQ(rig.server.count("a"), 1u) << "asked for a slow download again";
  rig.server.respond("a", 200, bytesOf(kAmpC));
  EXPECT_TRUE(rig.waitUntilPlaying(101));
}

TEST(SupersededLoadTest, PickedAgainWhilePreparingDoesNotDownloadAgain) {
  Rig rig;
  rig.download(101, "a");
  rig.audio->crawl(true);  // the load now waits out its fade before it commits
  rig.server.respond("a", 200, bytesOf(kAmpC));
  juce::Thread::sleep(100);
  rig.pick(101, "a");
  rig.audio->crawl(false);
  EXPECT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_EQ(rig.server.count("a"), 0u) << "downloaded again";
}

TEST(SupersededLoadTest, ReplacedPickStopsWaitingAtOnce) {
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  rig.pick(101, "a");  // the third worker waits for the running "a"
  juce::Thread::sleep(200);
  rig.pick(100, "amp");  // cached: all it needs is a worker
  EXPECT_TRUE(rig.waitUntilPlaying(100)) << "the replaced pick kept its worker";
  rig.server.respond("a", 500);
  juce::Thread::sleep(300);
  EXPECT_EQ(rig.server.count("a"), 0u) << "the replaced pick downloaded on its own";
}

TEST(SupersededLoadTest, FailedSharedDownloadStillGivesTheNewPickItsOwn) {
  // An error, and a whole body that is not a model.
  const juce::MemoryBlock junk("not a model", 11);
  for (const int status : {500, 200}) {
    SCOPED_TRACE(status);
    Rig rig;
    rig.download(101, "a");
    rig.download(102, "b");
    rig.pick(101, "a");
    juce::Thread::sleep(300);  // let the new pick join
    rig.server.respond("a", status, junk);
    ASSERT_TRUE(rig.server.waiting("a")) << "the new pick made no attempt of its own";
    rig.server.respond("a", 500);
    ASSERT_TRUE(rig.waitFor([&] { return rig.failed(); }));
    ASSERT_TRUE(rig.proc.retryModelLoad("amp"));
    rig.server.respond("a", 200, bytesOf(kAmpC));
    EXPECT_TRUE(rig.waitUntilPlaying(101));
  }
}

TEST(SupersededLoadTest, LaterPickJoinsTheReplacementAfterASharedFailure) {
  Rig rig;
  rig.download(101, "a");
  rig.pick(101, "a");
  rig.server.respond("a", 500);
  ASSERT_TRUE(rig.server.waiting("a"));
  rig.pick(101, "a");
  rig.server.respond("a", 200, bytesOf(kAmpC));
  ASSERT_FALSE(rig.server.waiting("a", 500)) << "the replacement was downloaded twice";
  ASSERT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_EQ(rig.savedBytes(101), bytesOf(kAmpC));
}

TEST(SupersededLoadTest, CutOffDownloadIsNotHandedToANewPick) {
  // A cab that stops half way still loads, so only a proven whole body may be
  // shared: not one short of its length, nor one that announced none.
  for (const bool announceLength : {true, false}) {
    SCOPED_TRACE(announceLength ? "length announced" : "no length");
    Rig rig(makeIrBlockTree("amp", 1, 100));
    rig.download(101, "a");
    rig.download(102, "b");
    rig.pick(101, "a");  // joins "a"
    juce::Thread::sleep(300);
    rig.server.cutOff("a", bytesOf("cab-ir-test-2.wav"), announceLength);
    ASSERT_TRUE(rig.server.waiting("a")) << "the new pick took the cut-off body";
    rig.server.respond("a", 200, bytesOf("cab-ir-test-2.wav"));
    ASSERT_TRUE(rig.waitUntilPlaying(101));
    EXPECT_EQ(rig.savedBytes(101), bytesOf("cab-ir-test-2.wav"));
  }
}

TEST(SupersededLoadTest, CutOffDownloadIsNotKeptForALaterPick) {
  // A cab that stops half way still prepares. Announced length or not, and
  // whatever asked for it, a replaced load must not keep it.
  const auto cab = bytesOf("cab-ir-test-2.wav");
  for (const juce::String route : {"model pick", "tone pick", "retry", "fallback"}) {
    for (const bool announceLength : {true, false}) {
      SCOPED_TRACE(route + (announceLength ? ", length announced" : ", no length"));
      Rig rig(makeIrBlockTree("amp", 1, 100));
      if (route == "tone pick")
        rig.swapTone(2, 101, "a", "wav");
      else if (route == "retry")
        rig.retryAfterFailure(101, "a");
      else
        rig.download(101, "a");
      rig.download(102, "b");
      if (route == "fallback") {
        rig.pick(101, "a");  // joins "a", then has to download on its own
        juce::Thread::sleep(200);
        rig.server.cutOff("a", cab, true);
        ASSERT_TRUE(rig.server.waiting("a")) << "no download of its own";
        rig.pick(102, "b");  // replaces it
      }
      rig.server.cutOff("a", cab, announceLength);  // "b" is still coming
      rig.waitForIdleWorkers(route == "fallback" ? 1 : 2);
      rig.server.respond("b", 200, bytesOf("cab-ir-test.wav"));
      ASSERT_TRUE(rig.waitUntilPlaying(102));

      rig.pick(101, "again");
      if (!rig.server.waiting("again", 3000)) {
        ADD_FAILURE() << "the cut-off body was cached";
        continue;
      }
      rig.server.respond("again", 200, cab);
      ASSERT_TRUE(rig.waitUntilPlaying(101));
      EXPECT_EQ(rig.savedBytes(101), cab);
    }
  }
}

TEST(SupersededLoadTest, DownloadThatCannotProveItsLengthStillLoads) {
  // No length at all, or one that counts compressed bytes.
  const auto cab = bytesOf("cab-ir-test-2.wav");
  const CompressedReply packed(cab);
  for (const bool compressed : {false, true}) {
    SCOPED_TRACE(compressed ? "compressed length" : "no length");
    Rig rig(makeIrBlockTree("amp", 1, 100));
    rig.download(101, "a");
    if (compressed)
      rig.server.sendAndClose("a", packed.headers, packed.sent, packed.sent.getSize());
    else
      rig.server.sendAndClose("a", {}, cab, cab.getSize());
    ASSERT_TRUE(rig.waitUntilPlaying(101));
    EXPECT_EQ(rig.savedBytes(101), cab);
  }
}

TEST(SupersededLoadTest, PickedAgainSharesAWholeBodyThatProvesNoLength) {
  // No length at all, or one that counts compressed bytes. A whole .nam or WAV
  // still proves itself, so the second pick must not download it again.
  const auto amp = bytesOf(kAmpC);
  juce::MemoryBlock marked("\xEF\xBB\xBF\r\n ", 6);  // a byte order mark, then blank space
  marked.append(amp.getData(), amp.getSize());
  for (const juce::String kind : {"amp", "amp behind a byte order mark", "cab"}) {
    const bool cab = kind == "cab";
    const auto body = cab ? bytesOf("cab-ir-test-2.wav") : kind == "amp" ? amp : marked;
    const CompressedReply packed(body);
    for (const bool compressed : {false, true}) {
      SCOPED_TRACE(kind + (compressed ? ", compressed length" : ", no length"));
      Rig rig(cab ? makeIrBlockTree("amp", 1, 100) : makeNamBlockTree("amp", 1, 100));
      rig.download(101, "a");
      rig.download(102, "b");
      rig.pick(101, "a");  // joins "a"
      juce::Thread::sleep(300);
      if (compressed)
        rig.server.sendAndClose("a", packed.headers, packed.sent, packed.sent.getSize());
      else
        rig.server.sendAndClose("a", {}, body, body.getSize());
      EXPECT_TRUE(rig.waitUntilPlaying(101)) << "the new pick did not get the first body";
      EXPECT_EQ(rig.server.count("a"), 0u) << "downloaded again";
      EXPECT_EQ(rig.savedBytes(101), body);
    }
  }
}

TEST(SupersededLoadTest, CutOffAmpWithoutALengthIsNotHandedToANewPick) {
  // A .nam is trusted without a length only because a cut-off one never parses.
  Rig rig;
  rig.download(101, "a");
  rig.download(102, "b");
  rig.pick(101, "a");  // joins "a"
  juce::Thread::sleep(300);
  rig.server.cutOff("a", bytesOf(kAmpC), false);
  ASSERT_TRUE(rig.server.waiting("a")) << "the new pick took the cut-off body";
  rig.server.respond("a", 200, bytesOf(kAmpC));
  ASSERT_TRUE(rig.waitUntilPlaying(101));
  EXPECT_EQ(rig.savedBytes(101), bytesOf(kAmpC));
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
  const juce::ScopeGuard cleanup{[&] { presets.deleteRecursively(); }};
  for (const bool sameId : {false, true}) {
    SCOPED_TRACE(sameId);
    Rig rig;
    rig.proc.setPresetStoreForTesting(presets);
    const auto original = rig.savedBytes(100);
    ASSERT_GT(original.getSize(), 0u);
    const juce::String preset = rig.proc.savePreset(sameId ? "same" : "start")["id"].toString();
    ASSERT_TRUE(preset.isNotEmpty());

    if (sameId)
      rig.swapTone(1, 100, "a");  // the target id matches, the running load must still lose
    else
      rig.download(101, "a");
    ASSERT_TRUE(rig.loaded() && rig.loading());
    ASSERT_TRUE(rig.waitFor([&] { return rig.audio->position() > 0; }));
    // Staged: the preset's engine is built aside and installed directly.
    ASSERT_TRUE(rig.proc.loadPreset(preset));
    EXPECT_TRUE(rig.loaded() && rig.loading()) << "the switch spliced before staging";
    ASSERT_TRUE(rig.waitUntilPlaying(100));
    EXPECT_EQ(rig.savedBytes(100), original);
    const auto restored = rig.audio->settledLoop();

    const size_t mark = rig.audio->position();
    rig.server.respond("a", 500);
    rig.waitForIdleWorkers(3);

    EXPECT_LT(rig.audio->difference(mark, restored), kSame);
    EXPECT_TRUE(rig.playingNow(100));
  }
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
