// One session-only ring per armed processor. Save detaches it at a callback
// boundary, so the file picker and writer can take as long as they need.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <future>
#include <memory>
#include <thread>

namespace t3k {

class RetrospectiveRecorder {
public:
  ~RetrospectiveRecorder();

  class Take {
  public:
    // Worker only. The destination must be a new directory.
    juce::Result writeFolder(const juce::File& destination) const;
    juce::Result writeZip(const juce::File& archive) const;
    juce::ValueTree preset;
    int latencySamplesAtSave = 0;

  private:
    friend class RetrospectiveRecorder;
    void copy(const juce::AudioBuffer<float>& buffer, int firstChannel) noexcept;
    bool writeWave(const juce::File& file, int firstChannel) const;

    std::unique_ptr<float[]> samples;
    int rate = 0, capacity = 0, channels = 0;
    int next = 0, count = 0;
    double bpm = 0;
  };

  // Host lifecycle and UI. Never serialized into host state or presets.
  void prepare(double sampleRate);
  void suspend();
  juce::Result start(int seconds);
  bool recording() const noexcept { return armed.load(); }
  int milliseconds() const noexcept { return elapsed.load(); }
  std::unique_ptr<Take> stop();

  // The editor can go away while we write. The processor joins the writer
  // before unloading, and no completion callback is posted into the host.
  using Export = std::pair<juce::File, juce::Result>;
  std::future<Export> exportTake(std::shared_ptr<const Take> take, const juce::File& directory,
                                 std::shared_ptr<juce::TemporaryFile> archive = {});

  // The selected DI goes in on entry and the final output on exit. The
  // audio thread never waits for a control operation or frees a take.
  class Block {
  public:
    Block(RetrospectiveRecorder&, const juce::AudioBuffer<float>&, juce::AudioProcessor& host) noexcept;
    ~Block() noexcept;

  private:
    RetrospectiveRecorder& owner;
    const juce::AudioBuffer<float>& buffer;
    Take* take = nullptr;
    JUCE_DECLARE_NON_COPYABLE(Block)
  };

private:
  juce::CriticalSection controls;
  juce::SpinLock boundary;
  std::unique_ptr<Take> ring;
  int rate = 0;
  std::atomic<bool> armed{false};
  std::atomic<int> elapsed{0};
  std::thread writer;
  std::atomic<bool> writing{false};
};

}  // namespace t3k
