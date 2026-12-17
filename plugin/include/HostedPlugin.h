#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <memory>

// A portable slot contains identity and opaque state, never a path to load.
// Only the standalone can attach an instance, on the message thread.
class HostedPlugin {
public:
  using Ptr = std::shared_ptr<HostedPlugin>;

  static juce::Array<juce::File> installed();
  static Ptr open(const juce::File& file, const HostedPlugin* saved, juce::String& error);
  static Ptr read(const juce::ValueTree&);
  Ptr recall() const;
  void write(juce::ValueTree&, bool history = false) const;
  bool matchesHistory(const juce::ValueTree&) const;
  bool capture();
  bool showEditor();
  void closeEditor();
  bool ready() const { return engine != nullptr; }
  const juce::String& title() const { return name; }
  double tailSeconds() const { return tail; }
  ~HostedPlugin();

  // Called exclusively by this block's audio lane. Stereo effects receive
  // duplicate input on a single-channel lane, then fold back to mono.
  enum class Result { processed, unavailable, failed };
  Result process(float* const* audio, int channels, int frames) noexcept;
  void alignDry(juce::AudioBuffer<float>& dry, int channels, int frames, int factor,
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
  juce::String key, name;
  // Chain undo owns the slot's settings, never its window or processor.
  // Presets and clipboard copies get independent state instead.
  struct Settings final : juce::ReferenceCountedObject {
    juce::CriticalSection lock;
    juce::var bytes;
  };
  juce::ReferenceCountedObjectPtr<Settings> settings{new Settings()};
  double tail = 0;
};
