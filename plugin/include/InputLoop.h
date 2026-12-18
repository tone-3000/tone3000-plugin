#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <memory>

// Standalone practice transport. A clip is immutable once recording stops.
// The UI owns allocation and file I/O. The audio thread only tries the lock,
// never grows a buffer and never releases the last reference to a clip.
class InputLoop {
public:
  struct Clip {
    Clip(double hz, int channels, int size, juce::String label)
        : audio(channels, size), rate(hz), name(std::move(label)) {}
    juce::AudioBuffer<float> audio;
    double rate;
    juce::String name;
    int frames = 0;
  };
  using Audio = std::shared_ptr<Clip>;
  using Saved = std::shared_ptr<const Clip>;
  static constexpr int maxSeconds = 60;
  enum class Mode { stopped, recording, playing, waiting, printing };
  struct Status {
    Mode mode;
    double rate, duration, position;
    juce::String name;
    bool hasPrint, compatible;
  };

  void prepare(double hz);
  void stop();
  void clear(bool output);
  bool record();
  bool play();
  bool printPass();
  bool load(Audio clip);
  Saved saved(bool output) const;
  Status status() const;

  // Returns an output offset only when this buffer contains a print.
  int input(juce::AudioBuffer<float>&, bool stereo);
  void output(const juce::AudioBuffer<float>&, int offset);

  static juce::Result read(const juce::File&, double rate, Audio&);
  static juce::Result write(const juce::File&, const Clip&);

private:
  mutable juce::SpinLock lock;
  std::atomic<bool> active{false};
  std::atomic<Mode> mode{Mode::stopped};
  std::atomic<double> rate{0};
  std::atomic<int> display{0};
  int cursor = 0;
  float blend = 0;
  Audio source, printed;
  bool printing() const { return mode == Mode::waiting || mode == Mode::printing; }
  void halt();
};
