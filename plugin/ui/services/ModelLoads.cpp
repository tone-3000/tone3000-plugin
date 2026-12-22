#include "ModelLoads.h"

#include <optional>
#include <utility>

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
  // The tone and model on the block, to tell whether it is still the one the
  // switch was made on.
  const auto held = [this, blockId]() -> std::optional<std::pair<int, int>> {
    const auto* block = chain_.state().findBlock(blockId);
    if (block == nullptr) return std::nullopt;
    return std::pair(block->tone.id, block->activeModelId);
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
