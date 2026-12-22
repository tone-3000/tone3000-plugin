#include "ModelLoads.h"

#include <optional>

namespace t3k::ui {

void ModelLoads::retry(const std::string& blockId) {
  if (!session_.authenticated()) {
    chain_.retryModelLoad(blockId);
    return;
  }
  // Session expired: the retry still runs and native falls back to whatever
  // token it holds.
  session_.ensureNativeAuth([this, blockId](const juce::String&) { chain_.retryModelLoad(blockId); });
}

void ModelLoads::switchModel(const std::string& blockId, const Model& model, std::function<void(bool)> done) {
  auto go = [this, blockId, model, done] {
    const bool ok = chain_.switchModel(blockId, model.id, model.raw);
    if (!ok) juce::Logger::writeToLog("Failed to switch model");
    if (done) done(ok);
  };
  if (model.modelUrl.startsWith("file:")) {
    go();
    return;
  }
  // What the switch was made on. Two presets can hold the same block, tone and
  // model, so the rig counts too: its generation moves when a preset is asked
  // for, its preset id when one that was still building lands.
  struct Target {
    int generation;
    juce::String preset;
    int toneId, modelId;
    bool operator==(const Target&) const = default;
  };
  const auto held = [this, blockId]() -> std::optional<Target> {
    const auto& state = chain_.state();
    const auto* block = state.findBlock(blockId);
    if (block == nullptr) return std::nullopt;
    return Target{chain_.rigGeneration(), state.preset ? state.preset->id : juce::String(), block->tone.id,
                  block->activeModelId};
  };
  session_.ensureNativeAuth([this, go, done, held, before = held()](const juce::String& error) {
    if (error.isNotEmpty()) {
      juce::Logger::writeToLog("Cannot switch model: TONE3000 session expired: " + error);
      if (done) done(false);
      return;
    }
    chain_.refresh();
    if (!before || held() != before) {
      if (done) done(false);
      return;
    }
    go();
  });
}

}  // namespace t3k::ui
