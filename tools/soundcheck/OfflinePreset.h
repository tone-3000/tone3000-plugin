#pragma once

#include "AppData.h"
#include "NAM/standard/a2/model.h"
#include "PresetFile.h"
#include "Processor.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>

namespace soundcheck {
using juce::File;
using juce::String;
using juce::ValueTree;
using Json = nlohmann::json;
constexpr int rate = 48000;

inline void require(bool ok, const String& message) {
  if (!ok)
    throw std::runtime_error(message.toStdString());
}

struct Workspace {
  File dir = File::getSpecialLocation(File::tempDirectory).getChildFile("soundcheck-" + juce::Uuid().toString());
  Workspace() {
    // Claim a new directory atomically before allowing recursive cleanup.
#if JUCE_WINDOWS
    const std::filesystem::path path(dir.getFullPathName().toWideCharPointer());
#else
    const std::filesystem::path path(dir.getFullPathName().toStdString());
#endif
    require(std::filesystem::create_directory(path), "Cannot create private preset store.");
  }
  ~Workspace() { dir.deleteRecursively(); }
};

struct Cue {
  File file;
  String label, playbackId, error;
  std::map<String, int> active;
  bool audible = false;
};

inline bool validA2(const Json& model, int expected = 0) {
  if (model.value("sample_rate", double(rate)) != rate)
    return false;
  if (model.at("architecture") == "SlimmableContainer" && expected == 0) {
    const auto& tiers = model.at("config").at("submodels");
    return tiers.is_array() && tiers.size() == 2 && tiers[0].at("max_value") == 0.5 &&
           tiers[1].at("max_value") == 1 && validA2(tiers[0].at("model"), 3) && validA2(tiers[1].at("model"), 8);
  }
  int channels = 0;
  if (model.at("architecture") != "WaveNet" || !nam::a2::is_a2_shape(model.at("config"), &channels) ||
      (expected && channels != expected))
    return false;
  const auto& weights = model.at("weights");
  return weights.is_array() && weights.size() == (channels == 3 ? 1871u : 12146u) &&
         std::all_of(weights.begin(), weights.end(), [](const Json& w) {
           return w.is_number() && std::isfinite(w.get<float>());
         });
}

inline bool validModel(const juce::MemoryBlock& bytes, bool nam) {
  if (nam) {
    if (bytes.getSize() > 4 * 1024 * 1024)
      return false;
    const auto* start = static_cast<const uint8_t*>(bytes.getData());
    try {
      return validA2(Json::parse(start, start + bytes.getSize()));
    } catch (const Json::exception&) {
      return false;
    }
  }
  juce::WavAudioFormat format;
  std::unique_ptr<juce::AudioFormatReader> ir(
      format.createReaderFor(new juce::MemoryInputStream(bytes, false), true));
  if (!ir || !std::isfinite(ir->sampleRate) || ir->sampleRate < 8000 || ir->sampleRate > 192000 || ir->numChannels < 1 ||
      ir->numChannels > 2 || ir->lengthInSamples < 1)
    return false;
  // Match ProcessorModelLoader's ten-second cap before resampling.
  const auto frames = std::min(ir->lengthInSamples, juce::int64(10 * ir->sampleRate));
  juce::AudioBuffer<float> data(int(ir->numChannels), static_cast<int>(frames));
  if (!ir->read(&data, 0, data.getNumSamples(), 0, true, true))
    return false;
  double energy = 0;
  for (int c = 0; c < data.getNumChannels(); ++c)
    for (int i = 0; i < data.getNumSamples(); ++i)
      energy += double(data.getSample(c, i)) * data.getSample(c, i);
  return std::isfinite(energy) && energy > 0;
}

inline void stage(Cue& cue, const PresetManager& store, int number) {
  require(cue.file.existsAsFile(), "Missing preset file.");
  require(cue.file.hasFileExtension("t3kpreset") && cue.file.getSize() <= 64 * 1024 * 1024,
          "Expected a .t3kpreset up to 64 MiB.");
  auto preset = t3k::presetfile::read(cue.file);
  auto snapshot = preset.getChildWithName("ChainSnapshot");
  require(int(preset["schemaVersion"]) == 1 && snapshot.getChildWithName("ChainBlocks").isValid() &&
              !snapshot.hasProperty("branchAfterBlockId"), "Invalid or unsupported preset. Save again in TONE3000.");
  for (const auto& param : preset.getChildWithName("Params"))
    require(param.hasProperty("value") && std::isfinite(float(param["value"])), "Invalid faceplate value.");

  std::set<String> ids;
  for (auto side : kChainSides) {
    const auto lane = snapshot.getChildWithName(chainSideTreeName(side));
    for (auto block : lane) {
      const auto type = block["type"].toString();
      const auto id = block["id"].toString();
      require(block.hasType("ChainBlock") && id.isNotEmpty() && ids.insert(id).second && ids.size() <= 64,
              "Invalid or duplicate block ID, or more than 64 blocks.");
      require(!block.hasProperty("effectType") && !block.hasProperty("pluginKey") &&
                  !block.getChildWithName("DynamicAmp").isValid() &&
                  (type == "insert" || type == "nam" || type == "ir"), "Unsupported block " + id);
      auto cache = block.getChildWithName("ModelCache");
      const int modelId = block["activeModelId"];
      const auto cached = cache.getChildWithProperty("modelId", modelId);
      // Strip artwork, unselected bank entries and all URL/path metadata before
      // any data reaches the processor, including parked lanes and insert slots.
      for (auto child = block.getChildWithName("LocalImage"); child.isValid();
           child = block.getChildWithName("LocalImage"))
        block.removeChild(child, nullptr);
      if (type == "insert") {
        block.removeProperty("toneJson", nullptr);
        block.removeAllChildren(nullptr);
        continue;
      }
      for (const auto* key : {"mix", "slimSize", "inputGain", "outputGain"}) {
        const double value = block.getProperty(key, 0.0);
        require(value >= 0.0 && value <= 1.0, "Invalid setting in " + id);
      }
      const auto* bytes = cached["data"].getBinaryData();
      require(block.hasProperty("activeModelId") && cached.hasType("CachedModel") && bytes && bytes->getSize(),
              "Missing embedded " + type + " model " + String(modelId) + " in " + id);
      require(validModel(*bytes, type == "nam"), "Invalid or unsupported embedded " + type + " in " + id);
      for (int i = cache.getNumChildren(); --i >= 0;) {
        const auto other = cache.getChild(i);
        if (other != cached) {
          require(int(other["modelId"]) != modelId, "Duplicate embedded model in " + id);
          cache.removeChild(i, nullptr);
        }
      }
      const auto tone = juce::JSON::parse(block["toneJson"].toString());
      require(tone.isObject(), "Invalid tone metadata in " + id);
      Json local = {{"format", type.toStdString()}, {"gear", tone["gear"].toString().toStdString()},
                    {"models", {{{"id", modelId}, {"name", "Embedded"}}}}};
      block.setProperty("toneJson", String(local.dump()), nullptr);
      if (side != ChainSide::Right || bool(snapshot["stereoEnabled"]))
        cue.active.emplace(id, modelId);
    }
  }
  // Distinct playback IDs make repeated occurrences observable even for A -> A.
  cue.playbackId = store.save("Cue " + String(number), preset).id;
  require(cue.playbackId.isNotEmpty(), "Could not stage a private playback copy.");
}
}  // namespace soundcheck
