#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include <functional>
#include <memory>

namespace t3k {

// One per desktop standalone processor. The editor controls it on the message
// thread. The callback never owns a reader, a writer, or decoded audio.
class PracticePlayer {
public:
  enum class Reduction { none, bass, guitar };
  enum class Take { idle, opening, recording, saving };
  struct Settings {
    int speed = 100, semitones = 0, volume = 50;
    double a = 0, b = 0;  // seconds on the original timeline
    bool loop = false, trainer = false;
    Reduction reduction = Reduction::none;
  };

  struct State {
    Settings settings;
    juce::String name, message;
    juce::File recoveredTake;  // staged WAV, possibly incomplete after a write error
    double duration = 0, position = 0, recorded = 0;
    std::array<float, 180> peaks{};
    bool loading = false, playing = false, ready = false;
    Take take = Take::idle;
  };

  PracticePlayer();
#if defined(T3K_TEST_FILES_DIR)
  using OpenStream = std::function<std::unique_ptr<juce::FileOutputStream>(const juce::File&, bool&)>;
  explicit PracticePlayer(OpenStream openStreamForTesting);
#endif
  ~PracticePlayer();
  void prepare(double outputRate);
  void setEnabled(bool);
  State state() const;
  void load(const juce::File&);
  void configure(Settings);
  void seek(double seconds);
  void play(bool);
  void record(const juce::File& destination);
  void stopRecording();

  // Audio thread only. Backing bypasses the rig but follows the same final
  // output gain, probe/tuner mutes and meters as the instrument.
  void mix(juce::AudioBuffer<float>&, bool stereo) noexcept;
  void capture(const juce::AudioBuffer<float>&, bool stereo) noexcept;

private:
  struct Worker;
  std::unique_ptr<Worker> worker;
};

}  // namespace t3k
