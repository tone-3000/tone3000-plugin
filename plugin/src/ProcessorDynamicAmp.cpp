#include "Processor.h"
#include <cmath>

// Performance moves happen before the lane fork. No allocation, history
// snapshot, map lookup or extra lock in the callback.
void TONE3000Processor::applyDynamicMidi(int axis, int value) {
  for (auto side : kChainSides) {
    if (side == ChainSide::Right && !rtStereoChains)
      continue;
    for (const auto& block : lane(side)) {
      auto& settings = block->dynamicSettings;
      if (!block->enabled || !block->loaded || block->modelLoading || !block->dynamicAmp ||
          !settings.layout || !settings.layout->grid.active[axis])
        continue;
      auto& knob = settings.position[axis];
      knob = value < 0 ? (knob < 0.5f ? 1.0f : 0.0f) : static_cast<float>(value - 1) / 127.0f;
      block->dynamicAmp->setPosition(settings);
      bumpChainRevision();
      return;
    }
  }
}

bool TONE3000Processor::setDynamicAmp(const std::string& blockId, const juce::var& models,
                                      const juce::String& manualAxis) {
  if (!models.isArray())
    return false;
  {
    juce::ScopedLock lock(chainMutex);
    auto* block = findBlockById(blockId);
    if (!block || block->type != ChainBlockType::NAM || block->modelLoading || !block->loaded)
      return false;

    if (models.size() > 0) {
      auto settings = DynamicAmpSettings::make(models, manualAxis, block->activeModelId,
                                               block->dynamicError);
      if (!settings.layout) {
        bumpChainRevision();
        return false;
      }
      queueDynamicAmpLoad(*block, std::move(settings), BankLoad::Edit);
      bumpChainRevision();
      return true;
    }
    block->setModelRequest(0);  // cancel even if no bank has landed yet
    if (!block->dynamicAmp) {
      if (block->dynamicSettings.layout)
        pushChainHistory();
      block->clearDynamicSettings();
      bumpChainRevision();
      return true;
    }
  }

  std::unique_ptr<DynamicAmp> retired;
  ChainEditFade fade(*this, kSwitchFadeSeconds);
  juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(blockId);
  if (!block || !block->dynamicAmp || block->modelLoading)
    return false;
  pushChainHistory();
  retired = std::move(block->dynamicAmp);
  block->clearDynamicSettings();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setDynamicAmpAxis(const std::string& blockId, const juce::String& axis,
                                          double normalized) {
  if (!std::isfinite(normalized))
    return false;
  juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(blockId);
  if (!block || !block->dynamicAmp || !block->dynamicSettings.layout || block->modelLoading)
    return false;
  auto& settings = block->dynamicSettings;
  for (int a = 0; a < capturegrid::numAxes; ++a) {
    if (axis != capturegrid::ids[a] || !settings.layout->grid.active[a])
      continue;
    const float value = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
    if (settings.position[a] == value)
      return true;
    pushChainHistory("dynamic:" + juce::String(blockId) + ":" + axis);
    settings.position[a] = value;
    block->dynamicAmp->setPosition(settings);
    deferredRevisionBump();
    return true;
  }
  return false;
}

TONE3000Processor::PreparedBlockModel TONE3000Processor::prepareDynamicAmp(
    const DynamicAmpSettings& settings, const CaptureBytes& bytes, double size, juce::String& error) {
  const auto& layout = *settings.layout;
  PreparedBlockModel result;
  DynamicAmp::Engines extras;
  try {
    int factor = 0, voices = 0;
    for (int i = 0; i < layout.grid.count; ++i) {
      const auto& model = layout.models[i];
      auto built = prepareBlockModelOffThread(ChainBlockType::NAM, bytes.at(layout.id(i)),
                                               model["name"].toString() + ".nam", size, true);
      auto* engine = built.namEngine.get();
      if (!built.success || !engine || engine->getModelSampleRate() != kChainBaseSampleRate ||
          (engine->hasInputLevel() && (!std::isfinite(engine->getInputLevel()) ||
                                      std::abs(engine->getInputLevel()) > 60.0))) {
        error = "Choose valid 48 kHz A2 captures with compatible calibration.";
        return {};
      }
      if (i > 0 && (factor != engine->getOversampleFactor() || voices != engine->getVoiceCount())) {
        error = "Audio settings changed while loading. Try again.";
        return {};
      }
      factor = engine->getOversampleFactor();
      voices = engine->getVoiceCount();
      if (i == layout.anchor)
        result = std::move(built);
      else
        extras[i] = std::move(built.namEngine);
    }

    result.dynamicAmp = std::make_unique<DynamicAmp>(std::move(extras), settings);
    error = result.dynamicAmp->validateAndPrepare(*result.namEngine, result.preparedBlockSize);
    if (error.isNotEmpty())
      return {};
    return result;
  } catch (const std::exception&) {
    error = "Could not prepare all captures.";
    return {};
  }
}

void TONE3000Processor::queueDynamicAmpLoad(ChainBlock& block, DynamicAmpSettings settings,
                                            BankLoad mode) {
  block.dynamicError.clear();
  block.setModelRequest(++modelGeneration, true);
  loadingThreadPool.addJob(std::function<void()>(
      [this, blockId = block.id, request = block.modelRequest, size = block.namSlimSize,
       settings = std::move(settings), mode]() mutable {
        // A superseded load (tone/model switch, undo, removal or a later
        // request) never publishes its cache, engine, error or history.
        const auto current = [&]() -> ChainBlock* {
          auto* live = findBlockById(blockId);
          return live && live->modelRequest == request ? live : nullptr;
        };
        CaptureBytes bytes;
        juce::String error;
        const auto& layout = *settings.layout;
        for (int i = 0; i < layout.grid.count; ++i) {
          const int id = layout.id(i);
          const auto& model = layout.models[i];
          auto& data = bytes[id];
          {
            juce::ScopedLock lock(chainMutex);
            auto* live = current();
            if (!live)
              return;
            if (const auto it = live->modelCache.find(id); it != live->modelCache.end())
              data = it->second;
          }
          const auto url = model["model_url"].toString();
          if (url.isNotEmpty()) {
            if (data.empty())
              data = fetchModelFromUrl(url);
            else
              refreshLocalStashCopy(url, data);
          }
          if (data.empty()) {
            error = "Could not load " + model["name"].toString() + ".";
            break;
          }
        }

        PreparedBlockModel prepared;
        if (error.isEmpty())
          prepared = prepareDynamicAmp(settings, bytes, size, error);
        {
          juce::ScopedLock lock(chainMutex);
          auto* live = current();
          if (!live)
            return;
          if (!prepared.success) {
            live->setModelRequest(0);
            live->dynamicError = error;
            if (mode != BankLoad::Edit) {
              // A restore can keep an audition or outgoing tone audible
              // until handover. Only an explicit retry knows that the
              // loaded engine is already this bank's anchor.
              for (auto& [id, data] : bytes)
                if (!data.empty())
                  live->modelCache.try_emplace(id, std::move(data));
              if (mode == BankLoad::RetryOnAnchor && live->loaded)
                live->modelLoading = false;
              else
                queueActiveModelLoad(*live, true);
            }
            bumpChainRevision();
            return;
          }
        }

        requestSwapFadeAndWait(blockId, true, request);
        juce::ScopedLock lock(chainMutex);
        auto* live = current();
        if (!live)
          return;
        if (mode == BankLoad::Edit) {
          pushChainHistory();
          // Keep moves made on the playing bank while its replacement
          // loaded, including MIDI. New axes start on the anchor.
          const auto& playing = live->dynamicSettings;
          if (playing.layout)
            for (int a = 0; a < capturegrid::numAxes; ++a)
              if (playing.layout->grid.active[a] && layout.grid.active[a])
                settings.position[a] = playing.position[a];
        }
        live->dynamicSettings = settings;
        live->modelCache.merge(bytes);
        applyPreparedModelToChainBlock(*live, ChainBlockType::NAM, prepared);
        // Old engines in prepared and redundant byte copies die after lock.
      }));
}
