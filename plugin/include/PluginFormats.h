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
}  // namespace plugin_formats
