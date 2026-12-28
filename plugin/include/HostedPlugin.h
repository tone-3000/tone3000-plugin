#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <map>
#include <memory>

// A portable slot contains identity and settings, never a path to load.
// Only the standalone can attach an instance, on the message thread.
class HostedPlugin : public std::enable_shared_from_this<HostedPlugin> {
public:
  using Ptr = std::shared_ptr<HostedPlugin>;

  static juce::Array<juce::File> installed();
  static Ptr open(const juce::File& file, const HostedPlugin* saved, juce::String& error);
#ifdef T3K_TEST_FILES_DIR
  static Ptr forTesting(std::unique_ptr<juce::AudioPluginInstance> instance);
#endif
  static Ptr read(const juce::ValueTree&);
  Ptr recall() const;
  void write(juce::ValueTree&, bool history = false) const;
  bool matchesHistory(const juce::ValueTree&) const;
  bool capture();
  // The vendor editor lives in its own window or docked in a component the
  // UI owns, never both. Whichever owner goes first deletes it, and the
  // instance always outlives it. Closing the window deletes the editor so a
  // card can dock it again. Message thread only; vendor code may pump
  // messages, so each call keeps this slot alive until it returns.
  bool showEditor();
  juce::AudioProcessorEditor* dockEditor(juce::Component& host);
  bool setDockScale(const juce::Component& host, float scale);
  void undockEditor(const juce::Component& host);
  bool editorInWindow() const;
  void closeEditor();
  bool ready() const { return engine != nullptr; }
  bool monoOnly() const noexcept;
  const juce::String& formatName() const { return format; }
  const juce::String& title() const { return name; }
  double tailSeconds() const { return tail; }
  ~HostedPlugin();

  // Prepare alongside the wet island while the chain is stopped or locked.
  void prepareDry(int factor, int maxBaseFrames);

  // Called exclusively by this block's audio lane. Stereo effects receive
  // duplicate input on a single-channel lane, then fold back to mono.
  enum class Result { processed, unavailable, failed };
  Result process(float* const* audio, int channels, int frames) noexcept;
  void alignDry(juce::AudioBuffer<float>& dry, int channels, int frames,
                juce::LinearSmoothedValue<float> fade) noexcept;
  // Park on the render thread, then flush the vendor's buffers on the
  // message thread. VST3 reset can deactivate and reactivate the component.
  bool park() noexcept;
  void flush();
  void reset() noexcept;

private:
  HostedPlugin();
  static Ptr create(const juce::File&, const HostedPlugin*, juce::String& error, bool remember);
  struct Engine;
  std::unique_ptr<Engine> engine;
  juce::String key, name, format{"VST3"};
  // Chain undo owns the slot's settings, never its window or processor.
  // Presets and clipboard copies get independent state instead.
  struct Settings final : juce::ReferenceCountedObject {
    juce::CriticalSection lock;
    juce::var bytes;
    std::map<juce::String, float> lv2Controls;
  };
  juce::ReferenceCountedObjectPtr<Settings> settings{new Settings()};
  double tail = 0;
};
