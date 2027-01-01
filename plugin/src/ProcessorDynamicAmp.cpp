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
          !settings.layout)
        continue;
      if (axis == MidiMapper::dynamicChannel) {
        const int groups = settings.layout->bank.groups;
        if (groups < 2)
          continue;
        // A CC splits its range evenly between the channels. Notes arrive as
        // a negative count, and each one steps to the next channel.
        const int next = value > 0 ? (value - 1) * groups / 128
                                   : (settings.channel - value % groups) % groups;
        // Repeated CC values must not restart a crossfade.
        if (next == settings.channel)
          return;
        settings.channel = next;
      } else {
        if (!settings.layout->exposes(axis))
          continue;
        // The pedal stays with this amp while its channel lacks the control.
        if (!settings.grid().active[axis])
          return;
        auto& knob = settings.position()[axis];
        const float next = value < 0 ? (knob < 0.5f ? 1.0f : 0.0f) : static_cast<float>(value - 1) / 127.0f;
        if (knob == next) return;
        knob = next;
      }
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
                                          double normalized, int expectedChannel) {
  if (!std::isfinite(normalized))
    return false;
  juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(blockId);
  if (!block || !block->dynamicAmp || !block->dynamicSettings.layout || block->modelLoading)
    return false;
  auto& settings = block->dynamicSettings;
  // MIDI may have switched channels since the editor painted this dial.
  if (expectedChannel >= 0 && expectedChannel != settings.channel) return false;
  for (int a = 0; a < capturegrid::numAxes; ++a) {
    if (axis != capturegrid::ids[a] || !settings.grid().active[a])
      continue;
    const float value = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
    if (settings.position()[a] == value)
      return true;
    pushChainHistory("dynamic:" + juce::String(blockId) + ":" + juce::String(settings.channel) + ":" + axis);
    settings.position()[a] = value;
    block->dynamicAmp->setPosition(settings);
    deferredRevisionBump();
    return true;
  }
  return false;
}

bool TONE3000Processor::setDynamicAmpChannel(const std::string& blockId, int index) {
  juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(blockId);
  if (!block || !block->dynamicAmp || !block->dynamicSettings.layout || block->modelLoading)
    return false;
  auto& settings = block->dynamicSettings;
  if (index < 0 || index >= settings.layout->bank.groups)
    return false;
  if (settings.channel == index)
    return true;
  pushChainHistory();
  settings.channel = index;
  block->dynamicAmp->setPosition(settings);
  bumpChainRevision();
  return true;
}

TONE3000Processor::PreparedBlockModel TONE3000Processor::prepareDynamicAmp(
    const DynamicAmpSettings& settings, const CaptureBytes& bytes, double size, juce::String& error,
    const std::function<void(int)>& captureReady) {
  const auto& layout = *settings.layout;
  PreparedBlockModel result;
  DynamicAmp::Engines extras;
  try {
    const int factor = chainOversampleFactor.load();
    const BankRequirements bank{factor, wantedNamVoices(), chainBaseBlockSize() * factor};
    for (int i = 0; i < layout.bank.count; ++i) {
      const auto& model = layout.models[i];
      const auto& data = bytes.at(layout.id(i));
      if (data.empty()) {
        error = "Could not load " + model["name"].toString() + ".";
        return {};
      }
      auto built = prepareBlockModelOffThread(ChainBlockType::NAM, data,
                                               model["name"].toString() + ".nam", size, &bank);
      auto* engine = built.namEngine.get();
      if (!built.success || !engine || engine->getModelSampleRate() != kChainBaseSampleRate ||
          (engine->hasInputLevel() && (!std::isfinite(engine->getInputLevel()) ||
                                      std::abs(engine->getInputLevel()) > 60.0))) {
        error = "Choose valid 48 kHz A2 captures with compatible calibration.";
        return {};
      }
      if (captureReady)
        captureReady(i);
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
        // Each download and engine build counts as progress for the restore
        // mute, but a superseded load must not extend another rig's hold.
        const auto progress = [&] {
          juce::ScopedLock lock(chainMutex);
          if (auto* live = current(); live && live->modelLoading)
            noteChainLoadProgress();
        };
        CaptureBytes bytes;
        juce::String error;
        const auto& layout = *settings.layout;
        for (int i = 0; i < layout.bank.count; ++i) {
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
          if (data.empty() && url.isNotEmpty())
            data = fetchModelFromUrl(url);
          if (data.empty())
            break;
          progress();
        }

        // A nonempty response can still be truncated or an error page.
        // Only captures we could build belong in the cache or local stash.
        int ready = 0;
        auto prepared = prepareDynamicAmp(settings, bytes, size, error, [&](int i) {
          ++ready;
          const auto url = layout.models[i]["model_url"].toString();
          if (url.isNotEmpty())
            refreshLocalStashCopy(url, bytes.at(layout.id(i)));
          progress();
        });
        {
          juce::ScopedLock lock(chainMutex);
          auto* live = current();
          if (!live)
            return;
          if (!prepared.success) {
            live->setModelRequest(0);
            live->dynamicError = error;
            // A retry can reuse the captures that prepared, including
            // those fetched by an unsuccessful first Enable.
            for (int i = 0; i < ready; ++i) {
              const int id = layout.id(i);
              live->modelCache.try_emplace(id, std::move(bytes.at(id)));
            }
            if (mode != BankLoad::Edit) {
              // A restore can keep an audition or outgoing tone audible
              // until handover. Only an explicit retry knows that the
              // loaded engine is already this bank's anchor.
              // The ordinary loader checks the anchor on its own. Evict a
              // bad embedded extra so that Retry can fetch a fresh copy.
              if (ready < layout.bank.count && ready != layout.anchor)
                live->modelCache.erase(layout.id(ready));
              if (mode == BankLoad::RetryOnAnchor && live->loaded && live->namEngine &&
                  live->namEngine->getOversampleFactor() == chainOversampleFactor.load() &&
                  live->namEngine->getVoiceCount() == wantedNamVoices()) {
                live->modelLoading = false;
              } else {
                if (mode == BankLoad::RetryOnAnchor)
                  live->loaded = false;  // the old anchor no longer fits the chain
                queueActiveModelLoad(*live, true);
              }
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
          // loaded, including MIDI. New axes start on a capture.
          settings.adopt(live->dynamicSettings);
        }
        live->dynamicSettings = settings;
        live->modelCache.merge(bytes);
        applyPreparedModelToChainBlock(*live, ChainBlockType::NAM, prepared);
        // Old engines in prepared and redundant byte copies die after lock.
      }));
}
