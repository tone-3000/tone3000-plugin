#pragma once

#include <juce_core/juce_core.h>

// These labels also travel with an offline slot. Recognise every format on
// every platform, but only offer formats compiled into the local host.
namespace plugin_formats {
inline juce::String label(const juce::File& file) {
  if (file.hasFileExtension("vst3")) return "VST3";
  if (file.hasFileExtension("lv2")) return "LV2";
  if (file.hasFileExtension("component")) return "AU";
  if (file.hasFileExtension("so")) return "LADSPA";
  return {};
}

inline bool supported(const juce::String& name) {
  if (name == "VST3" || name == "LV2") return true;
#if JUCE_PLUGINHOST_AU
  if (name == "AU") return true;
#endif
#if JUCE_PLUGINHOST_LADSPA
  if (name == "LADSPA") return true;
#endif
  return false;
}

inline bool selectable(const juce::File& file) {
  return supported(label(file)) && !file.getFileNameWithoutExtension().equalsIgnoreCase("TONE3000");
}

// A crash inside vendor code leaves the marker behind but releases its
// lock. A second standalone app may still be loading the very same effect.
inline juce::String recallLockName(const juce::File& marker) {
  return "TONE3000.recall." + juce::String::toHexString(marker.getFullPathName().hashCode64());
}

inline bool checkRecallMarkers(const juce::File& approval, bool reconnect) {
  const auto pattern = approval.getFileNameWithoutExtension() + ".*.loading";
  for (const auto& file : approval.getParentDirectory().findChildFiles(juce::File::findFiles, false, pattern)) {
    juce::InterProcessLock owner(recallLockName(file));
    if (!owner.enter(0) || !file.exists()) continue;
    if (!reconnect || !file.deleteFile()) return false;
  }
  return true;
}

template <typename Load>
auto tryRecall(const juce::File& approval, Load load) -> decltype(load()) {
  if (!checkRecallMarkers(approval, false)) return {};
  // Reuse lock names across launches. Never wait for another process on
  // the message thread, even if its plug-in has stopped responding.
  for (int i = 0; i < 32; ++i) {
    const auto marker = approval.withFileExtension(juce::String(i) + ".loading");
    juce::InterProcessLock owner(recallLockName(marker));
    if (!owner.enter(0)) continue;
    if (marker.exists() || marker.create().failed()) return {};
    auto plugin = load();
    marker.deleteFile();
    return plugin;
  }
  return {};
}
}  // namespace plugin_formats
