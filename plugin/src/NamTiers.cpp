#include "../include/NamTiers.h"
#include "NAM/get_dsp.h"
#include "NAM/standard/a2/model.h"
#include "a2_engine_dsp.h"
#include "nam_a2full.h"
#include "nam_a2lite.h"
#include <cmath>
#include <stdexcept>

namespace {

// Keep the container's calibration, even when the child model has a
// different loudness. Core validates each child's metadata on load too.
std::optional<double> level(const nlohmann::json& model, const char* key) {
  const auto meta = model.find("metadata");
  if (meta == model.end() || !meta->contains(key) || meta->at(key).is_null())
    return {};
  return meta->at(key).get<double>();
}

bool supported(const nlohmann::json& model, const char* architecture) {
  return model.value("architecture", "") == architecture &&
         nam::get_sample_rate_from_nam_file(model) == nam::a2::kSampleRate &&
         model.contains("weights") && model.at("weights").is_array();
}

template <typename Weights>
bool readChild(const nlohmann::json& entry, int expectedChannels, std::vector<float>& stream,
               int (*load)(Weights*, const float*, int)) {
  const auto& model = entry.at("model");
  int channels = 0;
  if (!supported(model, "WaveNet") ||
      !nam::a2::is_a2_shape(model.at("config"), &channels) || channels != expectedChannels)
    return false;

  nam::verify_config_version(model.at("version").get<std::string>());
  for (const auto* key : {"input_level_dbu", "output_level_dbu", "loudness"})
    level(model, key);
  stream = model.at("weights").get<std::vector<float>>();
  // Reject a bad inactive model now, before a player can switch to it.
  // The engine's own weight reader requires no signal history.
  auto scratch = std::make_unique<Weights>();
  if (load(scratch.get(), stream.data(), static_cast<int>(stream.size())) != 0)
    throw std::runtime_error("Invalid A2 weight count");
  return true;
}

}  // namespace

std::unique_ptr<NamTiers> NamTiers::read(const nlohmann::json& config) {
  if (!supported(config, "SlimmableContainer") || !config.at("weights").empty())
    return {};
  const auto& children = config.at("config").at("submodels");
  if (!children.is_array() || children.size() != 2)
    return {};
  const double split = children[0].at("max_value").get<double>();
  if (!(split > 0.0 && split < 1.0) || children[1].at("max_value").get<double>() != 1.0)
    return {};

  auto pair = std::make_unique<NamTiers>();
  if (!readChild(children[0], 3, pair->liteWeights, nam_a2lite_load_weights) ||
      !readChild(children[1], 8, pair->fullWeights, nam_a2full_load_weights))
    return {};

  nam::verify_config_version(config.at("version").get<std::string>());
  pair->breakpoint = split;
  pair->inputLevel = level(config, "input_level_dbu");
  pair->outputLevel = level(config, "output_level_dbu");
  pair->loudness = level(config, "loudness");
  return pair;
}

NamTiers::Bank NamTiers::make(size_t count, double size, int maxFrames) const {
  Bank result;
  result.reserve(count);
  const bool small = lite(size);
  for (size_t i = 0; i < count; ++i) {
    auto dsp = nam_a2_engine::create_dsp(small ? 3 : 8, small ? liteWeights : fullWeights,
                                         nam::a2::kSampleRate);
    if (inputLevel)
      dsp->SetInputLevel(*inputLevel);
    if (outputLevel)
      dsp->SetOutputLevel(*outputLevel);
    if (loudness)
      dsp->SetLoudness(*loudness);
    if (maxFrames > 0)
      dsp->ResetAndPrewarm(nam::a2::kSampleRate, maxFrames);
    result.push_back(std::move(dsp));
  }
  return result;
}

size_t NamTiers::historyBytes(bool lite) {
  return lite ? sizeof(nam_a2lite_state_t) : sizeof(nam_a2full_state_t);
}

size_t NamTiers::weightBytes() const {
  return (liteWeights.size() + fullWeights.size()) * sizeof(float);
}
