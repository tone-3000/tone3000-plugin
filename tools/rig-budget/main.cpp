#include "Processor.h"

#include "NAM/standard/a2/model.h"
#include "PresetFile.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <locale>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

#include "AppData.h"

namespace {
using juce::File;
using juce::String;
using juce::ValueTree;
using Audio = juce::AudioBuffer<float>;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr int rate = 48000;
constexpr int rounds = 5;

void check(bool ok, const String& why) {
  if (!ok)
    throw std::runtime_error(why.toStdString());
}

// Reject unusable paths before measuring. Still claim the folder exclusively
// when writing, since the destination can change during the renders.
void checkOutputFolder(const File& dir) {
  check(!dir.exists(), "Use a new folder. Existing files are never replaced.");
  check(dir.getParentDirectory().isDirectory(), "Choose a new folder under an existing directory.");
}

// An exclusive directory claim. In particular, never accept an existing
// directory (including an empty one) as an output destination.
void claim(const File& dir) {
#if JUCE_WINDOWS
  const auto path = std::filesystem::path(dir.getFullPathName().toWideCharPointer());
#else
  const auto path = std::filesystem::path(dir.getFullPathName().toStdString());
#endif
  std::error_code ec;
  check(std::filesystem::create_directory(path, ec), "Choose a new folder under an existing directory.");
}

struct Workspace {
  File dir = File::getSpecialLocation(File::tempDirectory).getChildFile("rig-" + juce::Uuid().toString());
  Workspace() { claim(dir); }
  ~Workspace() { dir.deleteRecursively(); }
};

struct Log final : juce::Logger {
  void logMessage(const String&) override {}
};
}  // namespace

// Resolve both AppData.h entry points here, so linking the processor from
// its static archive leaves the desktop app's AppData.cpp out. Even startup
// maintenance (e.g. aging out the dropped-model cache) sees a private store.
namespace t3k::appdata {
File root() {
  static Workspace scratch;
  return scratch.dir;
}
String adoptionReport() { return {}; }
}  // namespace t3k::appdata

namespace {
struct Tier {
  String id, label;
  bool full;
};
struct Rig {
  ValueTree original, playback;
  std::vector<Tier> tiers;
  juce::MemoryBlock seed;
  int active = 0;
};

// Only the two native A2 architectures are candidates. A single fixed
// capture stays in the chain, but it never becomes a fake Lite option.
int a2Channels(const Json& model) {
  int channels = 0;
  check(model.at("architecture") == "WaveNet" && model.value("sample_rate", double(rate)) == rate &&
            nam::a2::is_a2_shape(model.at("config"), &channels),
        "Use an embedded 48 kHz A2 model.");
  const auto& weights = model.at("weights");
  check(weights.is_array() && weights.size() == (channels == 3 ? 1871u : 12146u),
        "Unexpected A2 weights.");
  for (const auto& weight : weights)
    if (!weight.is_number() || !std::isfinite(weight.get<float>()))
      throw std::runtime_error("Invalid A2 weight.");
  return channels;
}

struct Capture {
  bool pair, canSeed;
};

// Rig to NAM reads the entire file, including the Full child, before
// training. A playable model need not meet its stricter input contract.
bool seedHeader(const Json& model) {
  return model.contains("version") && model.at("version") == "0.7.0" &&
         model.contains("sample_rate") && model.at("sample_rate") == rate;
}

bool seedModel(const Json& model) {
  if (!seedHeader(model) || std::abs(model.at("weights").back().get<double>()) < 1e-12)
    return false;
  const auto& layer = model.at("config").at("layers").at(0);
  for (const auto& activation : layer.at("activation"))
    if (std::abs(activation.at("negative_slope").get<double>() - 0.01) >= 1e-8)
      return false;
  for (const auto& weight : model.at("weights"))
    if (std::abs(weight.get<double>()) > 3.4e38)
      return false;
  return true;
}

Capture inspectCapture(const juce::MemoryBlock& bytes) {
  check(bytes.getSize() <= 4 * 1024 * 1024, "A2 file too large.");
  const auto* start = static_cast<const uint8_t*>(bytes.getData());
  const auto model = Json::parse(start, start + bytes.getSize());
  if (model.at("architecture") == "WaveNet")
    return {false, a2Channels(model) == 3 && seedModel(model)};
  check(model.at("architecture") == "SlimmableContainer" && model.value("sample_rate", double(rate)) == rate,
        "Expected an A2 capture.");
  const auto& sizes = model.at("config").at("submodels");
  check(sizes.is_array() && sizes.size() == 2 && sizes[0].at("max_value") == 0.5 &&
            sizes[1].at("max_value") == 1 && a2Channels(sizes[0].at("model")) == 3 &&
            a2Channels(sizes[1].at("model")) == 8,
        "Expected the standard Lite and Full A2 pair.");
  return {true, seedHeader(model) && seedModel(sizes[0].at("model")) && seedModel(sizes[1].at("model"))};
}

// A "cab" tag can override the player's long-IR classification. A teacher
// also needs a measured decay bound at the model's 48 kHz rate.
void checkTeacherIR(juce::AudioFormatReader& reader) {
  check(reader.lengthInSamples <= reader.sampleRate, "Use a cabinet IR of at most one second.");
  Audio samples(int(reader.numChannels), int(reader.lengthInSamples));
  check(reader.read(&samples, 0, samples.getNumSamples(), 0, true, true), "Cannot read the cabinet IR.");
  const int boundary = int(std::ceil(4096.0 * reader.sampleRate / rate));
  for (int c = 0; c < samples.getNumChannels(); ++c) {
    double total = 0, tail = 0;
    for (int i = 0; i < samples.getNumSamples(); ++i) {
      const double x = samples.getSample(c, i);
      total += x * x;
      if (i >= boundary)
        tail += x * x;
    }
    check(std::isfinite(total) && tail <= total * 1.0e-4, "Cabinet IR has a significant late response.");
  }
}

Rig inspect(const File& file, bool teacher) {
  check(file.existsAsFile() && file.hasFileExtension("t3kpreset") &&
            file.getSize() > 0 && file.getSize() <= 64 * 1024 * 1024,
        "Choose a .t3kpreset up to 64 MiB.");
  Rig rig;
  rig.original = t3k::presetfile::read(file);
  rig.playback = rig.original.createCopy();
  auto snapshot = rig.playback.getChildWithName("ChainSnapshot");
  check(snapshot.isValid() && snapshot.getChildWithName("ChainBlocks").isValid() &&
            !snapshot.hasProperty("branchAfterBlockId") && int(rig.original["schemaVersion"]) == 1,
        "Save a current TONE3000 preset first.");
  const bool stereo = snapshot["stereoEnabled"];
  check(!teacher || !stereo, "Use a single mono chain for a teacher render.");
  for (const auto& parameter : rig.playback.getChildWithName("Params"))
    check(std::isfinite(float(parameter["value"])), "Invalid faceplate value.");
  std::set<String> ids;
  for (auto side : kChainSides) {
    auto lane = snapshot.getChildWithName(chainSideTreeName(side));
    int index = 0;
    for (auto block : lane) {
      ++index;
      const auto type = block["type"].toString();
      const auto id = block["id"].toString();
      check(block.hasType("ChainBlock") && !block.hasProperty("effectType") &&
                !block.getChildWithName("DynamicAmp").isValid() && !block.hasProperty("pluginKey") &&
                (type == "nam" || type == "ir" || type == "insert"),
            "Only regular NAM and IR blocks are supported.");
      check(id.isNotEmpty() && ids.insert(id).second && ids.size() <= 64, "Invalid chain block IDs.");
      if (type == "insert")
        continue;
      for (const auto* key : {"mix", "slimSize", "inputGain", "outputGain"}) {
        const double value = block.getProperty(key, 0.0);
        check(value >= 0.0 && value <= 1.0, "Invalid block setting.");
      }
      const bool live = side != ChainSide::Right || stereo;
      const bool audible = live && bool(block.getProperty("enabled", true)) && double(block.getProperty("mix", 1.0)) > 0;
      check(!teacher || audible, "Remove parked, bypassed and fully dry blocks before printing.");
      rig.active += live ? 1 : 0;
      const int modelId = block["activeModelId"];
      auto cache = block.getChildWithName("ModelCache");
      const juce::MemoryBlock* bytes = nullptr;
      for (auto model : cache) {
        if (int(model["modelId"]) != modelId)
          continue;
        check(!bytes && model.hasType("CachedModel") && model["data"].isBinaryData(),
              "Invalid or duplicate embedded model.");
        bytes = model["data"].getBinaryData();
      }
      check(bytes && bytes->getSize() > 0, "Missing model. Wait for the rig to load and save again.");
      // Local tones can retain an entire folder of captures. The measurement
      // needs just the selected one, but a saved copy must keep the whole bank.
      for (int i = cache.getNumChildren(); --i >= 0;)
        if (int(cache.getChild(i)["modelId"]) != modelId)
          cache.removeChild(i, nullptr);
      if (type == "nam") {
        const auto capture = inspectCapture(*bytes);
        // Full-only stages still colour the teacher. The student starts
        // from the first active model that actually contains Lite weights.
        if (teacher && audible && capture.canSeed && rig.seed.getSize() == 0)
          rig.seed = *bytes;
        if (audible && capture.pair) {
          const auto size = double(block.getProperty("slimSize", 0.0));
          check(size == 0.0 || size == 1.0, "Choose Lite or Full on each A2 block.");
          rig.tiers.push_back({id, String(chainSideName(side)) + " " + String(index), size == 1.0});
        }
      } else {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> ir(
            format.createReaderFor(new juce::MemoryInputStream(*bytes, false), true));
        check(ir && ir->lengthInSamples > 0 && ir->lengthInSamples <= 30 * rate &&
                  ir->numChannels >= 1 && ir->numChannels <= 2 && ir->sampleRate >= 8000 &&
                  ir->sampleRate <= 192000, "Expected an embedded mono or stereo WAV impulse.");
        if (teacher)
          checkTeacherIR(*ir);
      }
      // The processor needs gear for its cab/reverb gain rule. It never needs a
      // download URL, a stash path or artwork to render the active capture.
      const auto tone = juce::JSON::parse(block["toneJson"].toString());
      check(tone.isObject(), "Invalid tone metadata.");
      Json local = {{"format", type.toStdString()}, {"gear", tone["gear"].toString().toStdString()},
                    {"models", {{{"id", modelId}, {"name", "Embedded"}}}}};
      block.setProperty("toneJson", String(local.dump()), nullptr);
      if (auto art = block.getChildWithName("LocalImage"); art.isValid())
        block.removeChild(art, nullptr);
    }
  }
  check(!teacher || rig.seed.getSize() > 0,
        "Rig to NAM needs an active A2 Lite or Lite + Full capture. Use NAM 0.7.0 with 48000 Hz "
        "specified throughout and a nonzero output scale on each model.");
  check(teacher || !rig.tiers.empty(), "No active capture offers both Lite and Full.");
  return rig;
}

void checkDuration(juce::int64 frames, bool teacher) {
  check(frames >= (teacher ? 4 : 2) * rate && frames <= (teacher ? 120 : 15) * rate,
        teacher ? "Rig to NAM needs a dry recording of 4 to 120 seconds." : "Choose a 2 to 15 second DI.");
}

Audio readDI(const File& source, bool teacher) {
  juce::WavAudioFormat wav;
  auto stream = source.createInputStream();
  check(stream != nullptr, "Could not open the DI.");
  std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(stream.release(), true));
  check(reader && reader->sampleRate == rate && reader->numChannels == 1,
        "Use a mono 48 kHz WAV recording.");
  checkDuration(reader->lengthInSamples, teacher);
  Audio audio(1, int(reader->lengthInSamples));
  check(reader->read(&audio, 0, audio.getNumSamples(), 0, true, false), "Could not read the DI.");
  for (int i = 0; i < audio.getNumSamples(); ++i)
    if (!std::isfinite(audio.getSample(0, i)))
      throw std::runtime_error("Invalid audio samples.");
  check(audio.getMagnitude(0, audio.getNumSamples()) > 1e-5f, "The DI is silent.");
  return audio;
}

void writeWav(const File& file, const Audio& audio, int bits = 32) {
  using Options = juce::AudioFormatWriterOptions;
  juce::WavAudioFormat wav;
  std::unique_ptr<juce::OutputStream> out = file.createOutputStream();
  check(out != nullptr, "Could not create WAV.");
  auto settings = Options().withSampleRate(rate).withBitsPerSample(bits).withNumChannels(audio.getNumChannels());
  if (bits == 32)
    settings = settings.withSampleFormat(Options::SampleFormat::floatingPoint);
  auto writer = wav.createWriterFor(out, settings);
  check(writer && writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()) && writer->flush(),
        "Could not write WAV.");
}


using Plan = std::vector<bool>;
Plan savedPlan(const Rig& rig) {
  Plan plan;
  for (const auto& tier : rig.tiers)
    plan.push_back(tier.full);
  return plan;
}

ValueTree variant(const ValueTree& source, const Rig& rig, const Plan& plan) {
  auto tree = source.createCopy();
  auto snapshot = tree.getChildWithName("ChainSnapshot");
  for (size_t i = 0; i < plan.size(); ++i)
    if (rig.tiers[i].full != plan[i])
      for (auto lane : snapshot)
        if (auto block = lane.getChildWithProperty("id", rig.tiers[i].id); block.isValid())
          block.setProperty("slimSize", plan[i] ? 1.0 : 0.0, nullptr);
  return tree;
}

void checkReady(const TONE3000Processor& proc, const Rig& rig, const Plan& plan, bool teacher) {
  const auto state = proc.getChainState(-1);
  int seen = 0;
  for (const auto* key : {"chain", "chainRight", "chainHead", "chainTail"}) {
    if (const auto* items = state[key].getArray()) {
      for (const auto& item : *items) {
        if (item["kind"].toString() == "insert")
          continue;
        ++seen;
        check(item["loaded"] && !item["loadFailed"] && !item["modelLoading"],
              "The processor could not load every embedded model.");
        check(!teacher || !bool(item["irLong"]), "Use a short cabinet IR for a teacher render.");
        for (size_t i = 0; i < plan.size(); ++i)
          if (item["blockId"].toString() == rig.tiers[i].id)
            check(double(item["params"]["slimSize"]) == (plan[i] ? 1.0 : 0.0), "Tier load failed.");
      }
    }
  }
  check(seen == rig.active, "The processor changed the chain layout.");
}

struct Timing {
  double p50, p99, peak;
  int over, count;
};
struct Run {
  Audio audio;
  Timing timing;
};

struct InvalidAudio : std::runtime_error {
  using std::runtime_error::runtime_error;
};

Run render(const Rig& rig, const Plan& plan, const Audio& di, int blockSize, bool teacher) {
  // One fresh processor per pass. The audio path is in its normal realtime
  // mode even though we feed it from disk without opening an audio device.
  static Log logger;
  juce::Logger::setCurrentLogger(&logger);
  TONE3000Processor proc(TONE3000Processor::StartupMaintenance::Skip);
  proc.setPresetStoreForTesting(t3k::appdata::root());
  const auto info = proc.presetStoreForTransfer().save("Playback", variant(rig.playback, rig, plan));
  proc.setRateAndBufferSizeDetails(rate, blockSize);
  proc.prepareToPlay(rate, blockSize);
  check(info.id.isNotEmpty() && proc.loadPreset(info.id), "Could not load the preset.");
  const auto end = Clock::now() + std::chrono::seconds(30);
  while (proc.isChainEditFadeHeld() && Clock::now() < end)
    juce::Thread::sleep(5);
  check(!proc.isChainEditFadeHeld(), "Timed out waiting for the rig.");
  checkReady(proc, rig, plan, teacher);
  if (teacher) {
    for (const auto* id : {"gateEnabled", "pitchEnabled", "spreadEnabled", "alignEnabled", "osEnabled"})
      check(proc.parameters.getRawParameterValue(id)->load() == 0.0f,
            String("Disable this setting for a teacher render: ") + id);
    check(!proc.isStereoMode() && proc.getLatencySamples() == 0, "The chain must be mono and zero-latency.");
  }

  juce::MidiBuffer midi;
  Audio block(2, blockSize);
  for (int i = 0; i < rate / 5; i += blockSize) {
    block.clear();
    proc.processBlock(block, midi);
  }

  Audio result(2, di.getNumSamples());
  std::vector<double> us;
  us.reserve(size_t(di.getNumSamples() / blockSize) + 1);
  const double deadline = 1.0e6 * blockSize / rate;
  for (int i = 0; i < di.getNumSamples(); i += blockSize) {
    const int n = std::min(blockSize, di.getNumSamples() - i);
    for (int c = 0; c < 2; ++c) {
      block.copyFrom(c, 0, di, 0, i, n);
      block.clear(c, n, blockSize - n);
    }
    const auto start = Clock::now();
    proc.processBlock(block, midi);
    us.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    for (int c = 0; c < 2; ++c)
      result.copyFrom(c, i, block, c, 0, n);
  }
  checkReady(proc, rig, plan, teacher);
  proc.releaseResources();
  for (int i = 0; i < result.getNumSamples(); ++i) {
    const float left = result.getSample(0, i), right = result.getSample(1, i);
    if (!std::isfinite(left) || !std::isfinite(right))
      throw InvalidAudio("The rig produced invalid samples.");
    if (teacher && left != right)
      throw std::runtime_error("The two outputs differ. Use a mono chain and center Balance.");
  }
  if (result.getMagnitude(0, result.getNumSamples()) <= 1e-5f)
    throw InvalidAudio("The rig produced silence.");
  std::sort(us.begin(), us.end());
  const int count = int(us.size());
  const int over = int(us.end() - std::upper_bound(us.begin(), us.end(), deadline));
  return {std::move(result), {us[(us.size() - 1) / 2], us[size_t(std::ceil(count * 0.99)) - 1],
                              us.back(), over, count}};
}

void print(const Rig& rig, const Audio& di, int blockSize, const File& out) {
  auto take = render(rig, savedPlan(rig), di, blockSize, true);
  take.audio.setSize(1, di.getNumSamples(), true);
  claim(out);
  writeWav(out.getChildFile("dry.wav"), di);
  writeWav(out.getChildFile("teacher.wav"), take.audio);
  check(out.getChildFile("seed.nam").appendData(rig.seed.getData(), rig.seed.getSize()), "Seed write failed.");
  std::cout << "Rendered " << di.getNumSamples() << " mono frames at 48000 Hz.\n";
}

// Compare stereo waveforms at matched overall RMS. The loudest residual
// passage is a listening aid, not a threshold for transparent quality.
struct Difference {
  double relative;
  int start, length;
  double levelDb = 0;
};
double energy(const Audio& audio) {
  double total = 0;
  for (int c = 0; c < audio.getNumChannels(); ++c)
    for (int i = 0; i < audio.getNumSamples(); ++i)
      total += double(audio.getSample(c, i)) * audio.getSample(c, i);
  return total;
}
Difference difference(const Audio& original, const Audio& trial) {
  const auto reference = energy(original);
  const auto gain = std::sqrt(reference / energy(trial));
  const int n = original.getNumSamples();
  const int length = std::min(n, 3 * rate);
  std::vector<double> residual(size_t(n) + 1, 0.0);
  int start = 0;
  double peak = -1, shared = 0, bestShared = 0;
  for (int i = 0; i < n; ++i) {
    double sum = 0;
    for (int c = 0; c < original.getNumChannels(); ++c) {
      const auto delta = original.getSample(c, i) - gain * trial.getSample(c, i);
      sum += delta * delta;
      // On equal residuals prefer a passage with signal in both takes.
      // Identical renders otherwise always select the first three seconds.
      const auto overlap = [&](int j) {
        return std::abs(double(original.getSample(c, j)) * trial.getSample(c, j));
      };
      shared += overlap(i);
      if (i >= length)
        shared -= overlap(i - length);
    }
    residual[size_t(i + 1)] = residual[size_t(i)] + sum;
    if (i + 1 >= length) {
      const auto window = residual[size_t(i + 1)] - residual[size_t(i + 1 - length)];
      if (window > peak || (window == peak && shared > bestShared)) {
        peak = window;
        bestShared = shared;
        start = i + 1 - length;
      }
    }
  }
  return {std::sqrt(residual.back() / reference), start, length, -20.0 * std::log10(gain)};
}

// The overall gain used to locate the passage can be misleading on the
// excerpt itself. Match exactly what the player hears, including the fades.
std::pair<Audio, Audio> listeningClips(const Audio& original, const Audio& trial, Difference passage) {
  auto excerpt = [passage](const Audio& source) {
    Audio clip(2, passage.length);
    for (int c = 0; c < 2; ++c)
      clip.copyFrom(c, 0, source, c, passage.start, passage.length);
    clip.applyGainRamp(0, 240, 0.0f, 1.0f);
    clip.applyGainRamp(passage.length - 240, 240, 1.0f, 0.0f);
    return clip;
  };
  auto a = excerpt(original), b = excerpt(trial);
  const auto ea = energy(a), eb = energy(b);
  check(ea > 0 && eb > 0, "One audition excerpt is silent. Choose another DI.");
  const auto target = std::min(ea, eb);
  a.applyGain(float(std::sqrt(target / ea)));
  b.applyGain(float(std::sqrt(target / eb)));
  const float peak = std::max(a.getMagnitude(0, passage.length), b.getMagnitude(0, passage.length));
  if (peak > 0.85f) {
    a.applyGain(0.85f / peak);
    b.applyGain(0.85f / peak);
  }
  return {std::move(a), std::move(b)};
}


struct Trial {
  explicit Trial(Plan choice) : plan(std::move(choice)) {}
  Plan plan;
  Audio audio;
  Difference sound{};
  std::string rejection;
  std::vector<Difference> errors;
  std::vector<Timing> runs;
  std::vector<double> sorted(double Timing::* metric) const {
    std::vector<double> stats;
    for (const auto& t : runs)
      stats.push_back(t.*metric);
    std::sort(stats.begin(), stats.end());
    return stats;
  }
  double median(double Timing::* metric) const { return sorted(metric)[rounds / 2]; }
  int overruns() const {
    int count = 0;
    for (const auto& t : runs)
      count += t.over;
    return count;
  }
};

// Bound the search. Change one block at a time, plus all eligible blocks.
// If the saved rig already uses Lite throughout, audition Full headroom.
std::vector<Trial> choices(const Plan& saved) {
  std::vector<Trial> trials;
  trials.emplace_back(saved);
  const bool toFull = std::find(saved.begin(), saved.end(), true) == saved.end();
  for (size_t i = 0; i < saved.size(); ++i) {
    if (saved[i] == toFull)
      continue;
    auto plan = saved;
    plan[i] = toFull;
    trials.emplace_back(plan);
  }
  if (trials.size() > 2)
    trials.emplace_back(Plan(saved.size(), toFull));
  check(trials.size() <= 10, "Compare up to eight active adjustable blocks at a time.");
  return trials;
}

struct Pick {
  size_t index;
  String reason;
};

Pick choose(const std::vector<Trial>& trials, double deadline) {
  const auto& baseline = trials.front();
  const bool upgrading = baseline.plan == Plan(baseline.plan.size(), false);
  auto fits = [deadline](const Trial& t) {
    return t.median(&Timing::p99) <= 0.8 * deadline && t.overruns() == 0;
  };
  auto candidate = [&](const Trial& t) {
    if (!fits(t))
      return false;
    return upgrading || (t.sorted(&Timing::p50).back() < baseline.sorted(&Timing::p50).front() &&
                         t.median(&Timing::p99) < baseline.median(&Timing::p99));
  };
  size_t best = 1;
  for (size_t i = 2; i < trials.size(); ++i) {
    const auto& a = trials[i];
    const auto& b = trials[best];
    bool better;
    if (candidate(a) != candidate(b))
      better = candidate(a);
    else if (!candidate(a))
      better = a.median(&Timing::p99) < b.median(&Timing::p99);
    else if (upgrading)
      better = std::count(a.plan.begin(), a.plan.end(), true) > std::count(b.plan.begin(), b.plan.end(), true);
    else
      better = a.sound.relative < b.sound.relative;
    if (better)
      best = i;
  }
  if (!upgrading && fits(baseline))
    return {best, "Keep the original. It already fits."};
  if (!candidate(trials[best]))
    return {best, "Keep the original. This run found no clear upgrade."};
  return {best, upgrading ? "Full fits the measured budget. Keep it only if you prefer the sound."
                          : "Lite reduced callback time with room to spare. Check the sound before saving."};
}

String planName(const Rig& rig, const Plan& plan) {
  juce::StringArray labels;
  for (size_t i = 0; i < plan.size(); ++i)
    labels.add(rig.tiers[i].label.substring(0, 1).toUpperCase() + rig.tiers[i].label.substring(1) +
               (plan[i] ? " Full" : " Lite"));
  return labels.joinIntoString(" / ");
}

void saveCopy(const Rig& rig, const Plan& plan, const File& out) {
  auto copy = variant(rig.original, rig, plan);
  copy.setProperty("id", juce::Uuid().toString(), nullptr);
  copy.setProperty("name", rig.original["name"].toString().substring(0, 100) + " (Performance)", nullptr);
  auto saved = out.getChildFile("Variant");
  claim(saved);
  const auto file = saved.getChildFile("Performance.t3kpreset");
  check(t3k::presetfile::write(file, copy) && t3k::presetfile::read(file).isEquivalentTo(copy),
        "Could not verify the new preset.");
}

#include "Optimizer.h"
#include "Report.h"

void writeComparison(const File& out, Json& info, const std::vector<Trial>& trials, size_t index) {
  const bool swap = index != 0 && juce::Random::getSystemRandom().nextBool();
  if (index == 0) {
    info["alternative"] = nullptr;
  } else {
    info["alternative"] = index;
    info["original"] = swap ? "B" : "A";
    info["start_frame"] = trials[index].sound.start;
    info["length"] = trials[index].sound.length;
  }
  // Keep the measurements even if a silent excerpt or WAV error prevents listening.
  claim(out);
  check(out.getChildFile("results.json").replaceWithText(String(info.dump(2))), "Could not write measurements.");
  if (index == 0)
    return;

  const auto clips = listeningClips(trials.front().audio, trials[index].audio, trials[index].sound);
  writeWav(out.getChildFile(swap ? "B.wav" : "A.wav"), clips.first, 24);
  writeWav(out.getChildFile(swap ? "A.wav" : "B.wav"), clips.second, 24);
  writeReport(out, info, trials);
}

void compare(const Rig& rig, const Audio& di, int blockSize, const File& out,
             std::optional<Limits> limits = {}) {
  auto trials = limits ? allChoices(savedPlan(rig)) : choices(savedPlan(rig));
  if (limits)
    std::cout << "Rig Optimizer: " << trials.size() << " settings, " << rounds
              << " passes each. Limits: " << limits->percent << "% residual, "
              << limits->db << " dB level change.\n";
  for (int pass = 0; pass < rounds; ++pass) {
    std::cout << "Measuring pass " << pass + 1 << " of " << rounds << "...\n" << std::flush;
    for (size_t j = 0; j < trials.size(); ++j) {
      auto& trial = trials[pass % 2 == 0 ? j : trials.size() - 1 - j];
      if (!trial.rejection.empty())
        continue;
      Run run;
      try {
        run = render(rig, trial.plan, di, blockSize, false);
      } catch (const InvalidAudio& failure) {
        if (!limits || &trial == &trials.front())
          throw;
        trial.rejection = failure.what();
        continue;
      }
      trial.runs.push_back(run.timing);
      if (pass == 0)
        trial.audio = std::move(run.audio);
      // Use one fixed reference, including when checking repeatability of
      // the original. This also bounds storage to one render per plan.
      if (limits)
        trial.errors.push_back(difference(trials.front().audio, pass == 0 ? trial.audio : run.audio));
    }
  }
  const auto& original = trials[0];
  const double deadline = 1.0e6 * blockSize / rate;
  Json info = {{"rate", rate}, {"block", blockSize}, {"deadline_us", deadline}, {"frames", di.getNumSamples()}};
  for (auto& trial : trials) {
    if (!trial.rejection.empty()) {
      info["trials"].push_back({{"plan", planName(rig, trial.plan).toStdString()}, {"status", trial.rejection}});
      continue;
    }
    trial.sound = limits ? trial.errors.front() : difference(original.audio, trial.audio);
    Json row = {{"plan", planName(rig, trial.plan).toStdString()}, {"residual_rms_ratio", trial.sound.relative}};
    for (const auto& t : trial.runs)
      row["passes"].push_back({{"p50_us", t.p50}, {"p99_us", t.p99}, {"max_us", t.peak},
                                {"callbacks", t.count}, {"over_budget", t.over}});
    info["trials"].push_back(row);
  }
  const auto pick = limits ? optimize(trials, deadline, *limits, info) : choose(trials, deadline);
  info["decision"] = pick.reason.toStdString();
  writeComparison(out, info, trials, pick.index);
  if (pick.index == 0) {
    std::cout << pick.reason << " See results.json for the measurements.\n";
    return;
  }
  std::cout << "Open listen.html in the new folder. Listen first, then reveal the two settings.\n"
               "Type SAVE to keep a separate copy of the alternative, or press Enter to finish.\n" << std::flush;
  std::string answer;
  if (std::getline(std::cin, answer) && answer == "SAVE") {
    saveCopy(rig, trials[pick.index].plan, out);
    std::cout << "Saved Variant/Performance.t3kpreset. The original is unchanged.\n";
  }
}


#include "SelfTest.h"
}  // namespace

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
  try {
    juce::ScopedJuceInitialiser_GUI gui;
    TONE3000Processor::disableMachineDefaultParametersForTesting();
    const auto cwd = File::getCurrentWorkingDirectory();
    if (argc == 2 && arg(1) == "--self-test") {
      selfTest(cwd.getChildFile("test/files"));
      return 0;
    }
    if (argc == 3 && arg(1) == "--example") {
      example(cwd.getChildFile("test/files"), cwd.getChildFile(arg(2)));
      return 0;
    }
    const bool teacher = argc > 1 && arg(1) == "--print-only";
    const bool optimizer = argc > 1 && arg(1) == "--optimize";
    const int first = optimizer ? 4 : teacher ? 2 : 1;
    check(argc == first + 3 || argc == first + 4,
          "Usage: RigBudget [--print-only | --optimize residual-percent level-dB] "
          "rig.t3kpreset dry.wav new-folder [32|64|128|256|512]");
    std::optional<Limits> limits;
    if (optimizer)
      limits = parseLimits(arg(2), arg(3));
    const auto block = argc == first + 4 ? arg(first + 3) : String("128");
    check(block == "32" || block == "64" || block == "128" || block == "256" || block == "512",
          "Unsupported block size.");
    auto out = cwd.getChildFile(arg(first + 2));
    checkOutputFolder(out);
    const auto rig = inspect(cwd.getChildFile(arg(first)), teacher);
    const auto di = readDI(cwd.getChildFile(arg(first + 1)), teacher);
    if (teacher)
      print(rig, di, block.getIntValue(), out);
    else
      compare(rig, di, block.getIntValue(), out, limits);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "RigBudget: " << e.what() << '\n';
    return 1;
  }
}
