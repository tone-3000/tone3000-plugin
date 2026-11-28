#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <memory>

class TakeRecorder {
public:
  TakeRecorder();
  ~TakeRecorder();

  void prepare(double sampleRate, int outputChannels);
  void release();
  // Returns true when playback replaces the output.
  bool process(juce::AudioBuffer<float>& output);

  juce::var state() const;
  juce::Result record(bool trimStart);
  void stop();
  juce::Result play();
  juce::Result seek(double seconds);
  juce::Result save(const juce::File& destination);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
