#include "StandaloneStateAutosave.h"

// The standalone filter window header expects the full GUI/audio module set
// to be visible first (same include order as StandaloneAudioSettings.cpp).
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/juce_audio_plugin_client.h>

#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

namespace StandaloneStateAutosave {

namespace {

// Saves when the activity pauses: the one callback Android delivers before
// every way the app can go away unseen (home, the app switcher and a swipe
// out of it, another app on top, the screen turning off). It arrives on the
// main thread, which is JUCE's message thread.
class SaveOnPause final : private juce::ActivityLifecycleCallbacks {
 private:
  void onActivityPaused(jobject) override {
    auto* holder = juce::StandalonePluginHolder::getInstance();
    if (holder == nullptr)
      return;

    holder->savePluginState();

    // savePluginState() only calls PropertySet::setValue, and PropertiesFile
    // defers the write to a 3-second timer the app may not live to see.
    if (auto* file = dynamic_cast<juce::PropertiesFile*>(holder->settings.get()))
      file->saveIfNeeded();
  }

  juce::ActivityLifecycleCallbackForwarder forwarder{juce::GlobalRef{juce::getAppContext()}, this};
};

}  // namespace

void install() {
  static SaveOnPause saver;
}

}  // namespace StandaloneStateAutosave
