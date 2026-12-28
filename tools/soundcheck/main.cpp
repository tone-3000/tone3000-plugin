#include "OfflinePreset.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <utility>
#if JUCE_MAC
#include <CoreFoundation/CoreFoundation.h>
#endif

// Supply the desktop archive's app-data entry points here. Even preferences
// and the processor's writable-directory check see only private storage.
namespace t3k::appdata {
juce::File root() {
  static soundcheck::Workspace scratch;
  return scratch.dir;
}
juce::String adoptionReport() { return {}; }
}  // namespace t3k::appdata

namespace soundcheck {
using Clock = std::chrono::steady_clock;
using Audio = juce::AudioBuffer<float>;
using Processor = TONE3000Processor;

struct SilentLog final : juce::Logger {
  SilentLog() { juce::Logger::setCurrentLogger(this); }
  ~SilentLog() override { juce::Logger::setCurrentLogger(nullptr); }
  void logMessage(const String&) override {}
};

struct Meter {
  int blocks = 0, over = 0, quiet = 0, longest = 0, clips = 0;
  bool invalid = false, haveSample = false;
  float previous[2]{}, peak = 0, jump = 0;
  double energy = 0, maxMs = 0;

  Meter finish(bool continueCue) {
    // Keep sample continuity for step detection. Count quiet frames only
    // within the same cue, including a run across the settling boundary.
    Meter fresh;
    fresh.quiet = continueCue ? quiet : 0;
    fresh.haveSample = haveSample;
    std::copy_n(previous, 2, fresh.previous);
    return std::exchange(*this, fresh);
  }

  void measure(const Audio& audio, double ms) {
    maxMs = std::max(maxMs, ms);
    over += ms > 1000.0 * audio.getNumSamples() / rate;
    for (int i = 0; i < audio.getNumSamples(); ++i) {
      float level = 0;
      for (int c = 0; c < 2; ++c) {
        const float x = audio.getSample(c, i);
        invalid |= !std::isfinite(x);
        level = std::max(level, std::abs(x));
        if (haveSample)
          jump = std::max(jump, std::abs(x - previous[c]));
        previous[c] = x;
        energy += double(x) * x;
      }
      haveSample = true;
      peak = std::max(peak, level);
      clips += level >= 1.0f;
      quiet = level < 0.0001f ? quiet + 1 : 0;
      longest = std::max(longest, quiet);
    }
    ++blocks;
  }

  String warnings(double change) const {
    juce::StringArray flags;
    if (invalid) flags.add("non-finite output");
    if (longest >= rate / 50) flags.add("possible dropout");
    if (clips) flags.add("clip risk");
    if (jump >= 0.25f) flags.add("sample jump");
    if (std::abs(change) >= 6) flags.add("level jump");
    if (over) flags.add("deadline risk");
    return flags.joinIntoString(", ");
  }
};

// Keep the same processor and sine phase across requests. As in the gapless
// preset tests, processBlock runs on its own paced thread while JUCE delivers
// the staged engine swap on the message thread.
struct Probe {
  std::mutex mutex;
  Meter meter;
  std::atomic<bool> stop{false};
  std::thread audio;

  ~Probe() {
    stop.store(true);
    audio.join();
  }

  Meter read(bool reset = false, bool continueCue = false) {
    std::lock_guard lock(mutex);
    if (!reset)
      return meter;
    return meter.finish(continueCue);
  }

  Probe(Processor& proc, int block)
      : audio([this, &proc, block] {
          Audio buffer(2, block);
          juce::MidiBuffer midi;
          float sine[192];  // 250 Hz at 48 kHz
          for (int i = 0; i < 192; ++i)
            sine[i] = 0.2f * std::sin(juce::MathConstants<float>::twoPi * i / 192.0f);
          int phase = 0;
          const auto period = std::chrono::nanoseconds(1000000000LL * block / rate);
          auto next = Clock::now();
          while (!stop.load()) {
            for (int i = 0; i < block; ++i) {
              buffer.setSample(0, i, sine[phase]);
              buffer.setSample(1, i, sine[phase]);
              phase = (phase + 1) % 192;
            }
            const auto start = Clock::now();
            proc.processBlock(buffer, midi);
            const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            {
              std::lock_guard lock(mutex);
              meter.measure(buffer, ms);
            }
            next += period;
            std::this_thread::sleep_until(next);
          }
        }) {}
};

struct Rehearsal final : private juce::Timer {
  Processor proc{Processor::StartupMaintenance::Skip};
  std::unique_ptr<Probe> probe;
  std::vector<Cue>& cues;
  const int block;
  size_t position = 0, previous = 0;
  int errors = 0, warnings = 0, transitions = 0;
  enum class Phase { request, loading, settling, measuring } phase = Phase::request;
  Clock::time_point start;
  int readyAt = 0;
  double loadMs = 0, previousDb = 0;
  Meter transition;
  float previousStep = 0;

  Rehearsal(std::vector<Cue>& list, int frames) : cues(list), block(frames) {
    proc.setPresetStoreForTesting(t3k::appdata::root().getChildFile("Playback"));
    proc.setRateAndBufferSizeDetails(rate, block);
    proc.prepareToPlay(rate, block);
    const auto store = proc.presetStoreForTransfer();
    for (size_t i = 0; i < cues.size(); ++i) {
      if (cues[i].error.isNotEmpty())
        continue;
      try {
        stage(cues[i], store, int(i + 1));
      } catch (const std::exception& e) {
        cues[i].error = e.what();
      }
    }
  }

  bool loaded(const Cue& cue) {
    const auto state = proc.getChainState(-1);
    if (state["preset"]["id"].toString() != cue.playbackId || proc.isChainEditFadeHeld())
      return false;
    std::map<String, int> active;
    for (const auto* key : {"chain", "chainRight", "chainHead", "chainTail"}) {
      if (const auto* lane = state[key].getArray()) {
        for (const auto& item : *lane) {
          if (item["kind"].toString() == "insert")
            continue;
          const auto id = item["blockId"].toString();
          require(!item["loadFailed"], "Model failed to load in " + id);
          if (item["modelLoading"])
            return false;
          require(bool(item["loaded"]), "No loaded engine in " + id);
          active.emplace(id, int(item["activeModelId"]));
        }
      }
    }
    require(active == cue.active, "Processor restored a different set of models.");
    return true;
  }

  void tick(Cue& cue) {
    if (phase == Phase::request) {
      std::cout << "[" << position + 1 << "] " << cue.label << "  " << std::flush;
      require(cue.error.isEmpty(), cue.error);
      if (probe)
        probe->read(true);
      start = Clock::now();
      phase = Phase::loading;
      require(proc.loadPreset(cue.playbackId), "Preset load failed.");
      return;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    require(elapsed < 30000, "Timed out waiting for the processor.");
    if (phase == Phase::loading) {
      if (!loaded(cue))
        return;
      loadMs = elapsed;
      if (!probe)
        probe = std::make_unique<Probe>(proc, block);
      readyAt = probe->read().blocks;
      phase = Phase::settling;
      return;
    }

    const auto m = probe->read();
    if (phase == Phase::settling) {
      if ((m.blocks - readyAt) * block < rate / 4)
        return;
      // The first cue has no outgoing audio. Exclude its startup fade.
      transition = probe->read(true, previous != 0);
      if (!previous)
        transition = {};
      phase = Phase::measuring;
      return;
    }
    const int frames = m.blocks * block;
    if (frames < rate / 8)
      return;
    require(loaded(cue), "Playback changed while measuring.");
    const auto db = 10 * std::log10(std::max(1e-12, m.energy / (2 * frames)));
    cue.audible = !m.invalid && !transition.invalid && std::isfinite(db) && db > -80;
    const auto delta = previous ? db - previousDb : 0;
    Meter total = m;
    total.blocks += transition.blocks;
    total.over += transition.over;
    total.clips += transition.clips;
    total.invalid |= transition.invalid;
    total.maxMs = std::max(m.maxMs, transition.maxMs);
    total.peak = std::max(m.peak, transition.peak);
    total.longest = std::max(m.longest, transition.longest);
    // Compare the transition against the settled sound on both sides.
    // A consistently distorted signal alone is not a switch discontinuity.
    total.jump = transition.jump > 1.25f * std::max(m.jump, previousStep) ? transition.jump : 0;
    previousStep = m.jump;
    const auto flags = total.warnings(delta);
    if (flags.isNotEmpty())
      ++warnings;
    std::cout << (flags.isEmpty() ? String("OK") : "CHECK " + flags)
              << "\n    ready ~" << String(loadMs, 1) << " ms";
    if (previous) {
      ++transitions;
      std::cout << " from [" << previous << "], mute " << proc.getLastChainEditMute().ms
                << " ms, change " << String(delta, 1) << " dB";
    }
    std::cout << ", RMS " << String(db, 1) << " dBFS, peak " << String(total.peak, 3)
              << ", clips " << total.clips << ", quiet " << String(1000.0 * total.longest / rate, 2)
              << " ms, switch step " << String(transition.jump, 3) << ", settled step " << String(m.jump, 3) << ", slowest callback " << String(total.maxMs, 3)
              << " ms, over budget " << total.over << "/" << total.blocks << "\n";
    previous = ++position;
    previousDb = db;
    phase = Phase::request;
  }

  void timerCallback() override {
    try {
      tick(cues[position]);
    } catch (const std::exception& e) {
      std::cout << "ERROR " << e.what() << "\n";
      if (phase != Phase::request) {
        probe.reset();
        previous = 0;
      }
      ++position;
      ++errors;
      phase = Phase::request;
    }
    if (position == cues.size()) {
      stopTimer();
      probe.reset();
#if !JUCE_MAC
      juce::MessageManager::getInstance()->stopDispatchLoop();
#endif
    }
  }

  int run() {
    std::cout << "Offline rehearsal | 48 kHz | " << block << " frames | "
              << String(1000.0 * block / rate, 3) << " ms budget | no audio device\n";
    startTimer(10);
#if JUCE_MAC
    // A console host has no NSApplication running. Pump the main run loop
    // directly so JUCE timers and asynchronous preset loads are delivered.
    while (position < cues.size()) {
      const auto status = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
      if (status == kCFRunLoopRunFinished || status == kCFRunLoopRunStopped)
        break;
    }
#else
    juce::MessageManager::getInstance()->runDispatchLoop();
#endif
    require(position == cues.size(), "Rehearsal interrupted.");
    std::cout << transitions << " transitions, " << errors << " errors, " << warnings << " cues to check.\n";
    return errors ? 1 : warnings ? 2 : 0;
  }
};

// Read an explicitly supplied copy of Live's t3k.live.setlists value. Resolve
// IDs by header in the supplied directory, never as paths from the JSON.
std::vector<Cue> liveSet(const File& json, const String& name, const File& library) {
  require(library.isDirectory() && json.existsAsFile() && json.getSize() <= 4 * 1024 * 1024,
          "Provide a Live JSON file up to 4 MiB and a preset directory.");
  const auto sets = juce::JSON::parse(json.loadFileAsString());
  require(sets.isArray(), "Expected an array of Live setlists.");
  juce::var slots;
  for (const auto& set : *sets.getArray()) {
    if (set["name"].toString() == name) {
      require(slots.isVoid() && set["slots"].isArray(), "Duplicate or invalid setlist.");
      slots = set["slots"];
    }
  }
  require(slots.isArray() && slots.size() > 0 && slots.size() <= 128,
          "Choose an existing setlist with 1 to 128 cues.");
  std::map<String, File> files;
  for (bool factory : {false, true}) {
    const auto dir = factory ? library.getChildFile("Factory") : library;
    for (const auto& f : dir.findChildFiles(File::findFiles, false, "*.t3kpreset")) {
      if (f.getSize() > 64 * 1024 * 1024)
        continue;
      const auto header = t3k::presetfile::readHeader(f);
      if (header.valid) {
        const auto id = String(factory ? "factory:" : "user:") +
                        (header.id.isEmpty() ? f.getFileNameWithoutExtension() : header.id);
        if (!files.emplace(id, f).second)
          files[id] = File();
      }
    }
  }
  std::vector<Cue> cues;
  for (const auto& slot : *slots.getArray()) {
    const auto id = slot["id"].isString() ? slot["id"].toString() : String();
    Cue cue{files[id], slot["name"].toString() + " (" + id + ")"};
    if (cue.file == File())
      cue.error = "Missing or ambiguous preset ID.";
    cues.push_back(cue);
  }
  return cues;
}

void selfTest(const File& root) {
  Meter m;
  Audio audio(2, rate / 50);
  audio.clear();
  m.measure(audio, 25);
  audio.setSample(1, 0, 1.0f);
  m.measure(audio, 1);
  const auto flags = m.warnings(6);
  require(m.longest == rate / 50 && m.over == 1 && m.clips == 1 && m.jump == 1 &&
              flags.contains("possible dropout") && flags.contains("sample jump") && flags.contains("clip risk") &&
              flags.contains("deadline risk") && flags.contains("level jump"), "Meter checks failed.");

  Audio halfGap(2, rate / 100);
  halfGap.clear();
  m.finish(false);
  m.measure(halfGap, 1);
  require(m.longest == rate / 100 && m.warnings(0).isEmpty(), "Carried silence into a new cue.");
  m.finish(true);
  m.measure(halfGap, 1);
  require(m.longest == rate / 50 && m.warnings(0).contains("possible dropout"),
          "Lost a quiet run crossing the settling boundary.");

  const auto fixtures = root.getChildFile("resources/factory-presets");
  const auto first = fixtures.getChildFile("Ampeg Bass Drive.t3kpreset");
  const auto second = fixtures.getChildFile("Bogner Fullstack.t3kpreset");
  const auto original = t3k::presetfile::read(first);
  require(original.isValid() && second.existsAsFile(), "Run --self-test at the repository root.");
  auto damaged = original.createCopy();
  auto lane = damaged.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
  const auto amp = lane.getChildWithProperty("type", "nam");
  const auto cache = amp.getChildWithName("ModelCache");
  auto model = cache.getChildWithProperty("modelId", amp["activeModelId"]);
  require(model.isValid(), "Expected a factory amp.");
  const auto scratch = t3k::appdata::root();
  const auto missing = scratch.getChildFile("missing.t3kpreset");
  const auto broken = scratch.getChildFile("broken.t3kpreset");
  damaged.setProperty("id", "duplicate", nullptr);
  model.removeProperty("data", nullptr);
  require(t3k::presetfile::write(missing, damaged), "Could not write missing model case.");
  model.setProperty("data", juce::var(juce::MemoryBlock("bad", 3)), nullptr);
  require(t3k::presetfile::write(broken, damaged), "Could not write invalid model case.");
  const auto a = t3k::presetfile::readHeader(missing), b = t3k::presetfile::readHeader(broken);
  require(a.valid && b.valid && a.id == "duplicate" && b.id == a.id, "Expected duplicate preset headers.");

  const auto json = scratch.getChildFile("sets.json");
  const auto demo = scratch.getChildFile("demo.t3kpreset");
  auto example = original.createCopy();
  example.setProperty("id", "example", nullptr);
  require(t3k::presetfile::write(demo, example) &&
              json.replaceWithText(R"([{"name":"Gig","slots":[{"id":"user:example","name":"A"},
                  {"id":"user:gone","name":"B"},{"id":"user:duplicate","name":"C"},
                  {"id":"user:example","name":"A"}]}])"),
          "Could not write example setlist.");
  auto list = liveSet(json, "Gig", scratch);
  require(list.size() == 4 && list[0].file == demo && list[1].error.isNotEmpty() && list[3].file == demo,
          "Live order and missing slots must be preserved.");
  {
    Rehearsal staged(list, 128);
    require(list[2].error.contains("ambiguous") && list[3].playbackId.isNotEmpty(),
            "Staging must preserve duplicate ID errors and prepare the following cue.");
  }

  std::vector<Cue> cues{{first, "A"}, {missing, "Expected missing model"}, {broken, "Expected invalid model"},
                        {scratch.getChildFile("absent.t3kpreset"), "Expected missing file"}, {second, "B"}, {first, "A"}};
  Rehearsal run(cues, 128);
  run.run();
  require(cues[0].audible && cues[4].audible && cues[5].audible &&
              run.errors == 3 && run.transitions == 2 && cues[1].error.contains("Missing embedded") &&
              cues[2].error.contains("Invalid or unsupported embedded") && cues[3].error.contains("Missing preset") &&
              original.isEquivalentTo(t3k::presetfile::read(first)),
          "Expected A -> B -> A playback, three rejected inputs, audible output and unchanged source.");
  std::cout << "Soundcheck self-test passed. The three errors above were intentional.\n";
}
}  // namespace soundcheck

#if JUCE_WINDOWS
int wmain(int argc, wchar_t** argv) {
  const auto arg = [argv](int i) { return juce::String(argv[i]); };
#else
#include <sys/stat.h>
int main(int argc, char** argv) {
  // Restrict newly staged presets and JUCE temporary IRs to this user.
  const auto mask = umask(077);
  umask(mask | 077);
  const auto arg = [argv](int i) { return juce::String::fromUTF8(argv[i]); };
#endif
  using namespace soundcheck;
  try {
    juce::ScopedJuceInitialiser_GUI gui;
    SilentLog log;
    Processor::disableMachineDefaultParametersForTesting();
    const auto cwd = File::getCurrentWorkingDirectory();
    if (argc == 2 && arg(1) == "--self-test") {
      selfTest(cwd);
      return 0;
    }
    const String usage = "Soundcheck [--block 32|64|128|256|512] cue.t3kpreset ...\n"
                         "Soundcheck [--block N] --live sets.json set-name preset-directory\n"
                         "Soundcheck --self-test";
    if (argc == 2 && arg(1) == "--help") {
      std::cout << usage << "\n";
      return 0;
    }
    int first = 1, block = 128;
    if (argc > 2 && arg(1) == "--block") {
      const String value(argv[2]);
      require(value == "32" || value == "64" || value == "128" || value == "256" || value == "512", usage);
      first = 3;
      block = value.getIntValue();
    }
    require(argc > first && argc - first <= 128, usage);
    std::vector<Cue> cues;
    if (arg(first) == "--live") {
      require(argc == first + 4, usage);
      cues = liveSet(cwd.getChildFile(arg(first + 1)), arg(first + 2),
                     cwd.getChildFile(arg(first + 3)));
    } else {
      for (int i = first; i < argc; ++i)
        cues.push_back({cwd.getChildFile(arg(i)), arg(i)});
    }
    return Rehearsal(cues, block).run();
  } catch (const std::exception& e) {
    std::cerr << "Soundcheck: " << e.what() << "\n";
    return 1;
  }
}
