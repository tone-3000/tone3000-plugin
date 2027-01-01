#include "Processor.h"

void TONE3000Processor::refreshEffectTailLength() {
  double seconds = 0.0;
  for (const auto& blocks : lanes)
    for (const auto& block : blocks)
      if (block->enabled && block->plugin) seconds += block->plugin->tailSeconds();
  effectTailSeconds.store(static_cast<float>(seconds));
}

bool TONE3000Processor::supportsHostedPlugins() const {
#if JUCE_PLUGINHOST_VST3 || defined(T3K_TEST_FILES_DIR)
  return wrapperType == wrapperType_Standalone;
#else
  return false;
#endif
}

bool TONE3000Processor::capturePluginStates() {
  if (!supportsHostedPlugins() || !juce::MessageManager::existsAndIsCurrentThread()) return true;
  // livePlugins also holds retired effects until their last user lets go.
  // Take strong references to the current rig, then call vendors unlocked.
  std::vector<HostedPlugin::Ptr> plugins;
  plugins.reserve(livePlugins.size());
  const auto revision = chainRevision.load();
  {
    const juce::ScopedLock lock(chainMutex);
    for (const auto& blocks : lanes)
      for (const auto& block : blocks)
        if (block->plugin && block->plugin->ready()) plugins.push_back(block->plugin);
  }
  bool complete = true;
  for (const auto& plugin : plugins)
    if (!plugin->capture()) complete = false;
  // A nested message loop may have run cleanup while we held the old rig.
  if (chainRevision.load() != revision) triggerAsyncUpdate();
  return complete;
}

bool TONE3000Processor::captureBlockPlugin(const std::string& id, HostedPlugin::Ptr& plugin) {
  const auto revision = chainRevision.load();
  {
    const juce::ScopedLock lock(chainMutex);
    const auto* source = findBlockById(id);
    if (!source || source->type == ChainBlockType::INSERT) return false;
    plugin = source->plugin;
  }
  // Only the copied slot needs fresh state. Vendor calls can pump messages,
  // so the caller rechecks the slot under the lock before serializing it.
  if (!plugin || !plugin->ready()) return true;
  if (!juce::MessageManager::existsAndIsCurrentThread()) return false;
  const bool captured = plugin->capture();
  if (chainRevision.load() != revision) triggerAsyncUpdate();
  return captured;
}

void TONE3000Processor::serviceHostedPlugins() {
  // A vendor can run a nested message loop while closing its window or
  // resetting. Never let foreign code run during a vector mutation.
  std::vector<HostedPlugin::Ptr> retired;
  for (auto& plugin : livePlugins)
    if (plugin.use_count() == 1) retired.push_back(std::move(plugin));
  std::erase(livePlugins, nullptr);
  retired.clear();
  const auto current = livePlugins;
  for (const auto& plugin : current) plugin->flush();

  std::vector<std::pair<std::string, HostedPlugin::Ptr>> pending;
  {
    const juce::ScopedLock lock(chainMutex);
    for (const auto& blocks : lanes)
      for (const auto& block : blocks)
        if (block->plugin && block->modelLoading) pending.emplace_back(block->id, block->plugin);
  }
  for (const auto& [id, slot] : pending)
    attachPlugin(id, slot, slot->recall());
}

bool TONE3000Processor::attachPlugin(const std::string& id, const HostedPlugin::Ptr& expected,
                                     HostedPlugin::Ptr instance) {
  const juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(id);
  // A recall or removal while the vendor pumped messages retires this load.
  if (!block || block->plugin != expected) return false;
  block->modelLoading = false;
  block->loaded = instance != nullptr;
  block->loadFailed = !instance;
  if (instance) {
    instance->prepareDry(block->irBaseRateIsland.getFactor(), juce::jmax(1, chainBaseBlockSize()));
    if (expected->ready()) triggerAsyncUpdate();  // retire a failed instance after reconnect
    livePlugins.push_back(instance);
    block->plugin = std::move(instance);
    block->wetFadeGain.setCurrentAndTargetValue(0);
  }
  refreshEffectTailLength();
  bumpChainRevision();
  return block->loaded;
}

bool TONE3000Processor::reconnectPlugin(std::string id, const juce::File& file, juce::String& error) {
  if (!supportsHostedPlugins()) return false;
  HostedPlugin::Ptr saved;
  {
    const juce::ScopedLock lock(chainMutex);
    auto* block = findBlockById(id);
    if (!block || !block->plugin || block->loaded || block->modelLoading) return false;
    saved = block->plugin;
  }
  auto instance = HostedPlugin::open(file, saved.get(), error);
  return instance && attachPlugin(id, saved, std::move(instance));
}

bool TONE3000Processor::showHostedEditor(const std::string& id) {
  const auto plugin = hostedPlugin(id);
  return plugin && plugin->showEditor();
}

HostedPlugin::Ptr TONE3000Processor::hostedPlugin(const std::string& id) {
  if (!supportsHostedPlugins()) return {};
  const juce::ScopedLock lock(chainMutex);
  auto* block = findBlockById(id);
  // A failed instance stays attached until Reconnect replaces it.
  return block && block->plugin && block->plugin->ready() && block->loaded ? block->plugin : nullptr;
}

void TONE3000Processor::serviceHostedPluginsSoon() {
  if (supportsHostedPlugins()) triggerAsyncUpdate();
}

void TONE3000Processor::closeHostedEditors() {
  const auto current = livePlugins;
  for (const auto& plugin : current)
    plugin->closeEditor();
}
