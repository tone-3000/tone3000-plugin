#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>

/**
 * Click track mixed on top of the output. One identical click per beat; 0 BPM
 * is silence. Beats are counted from -0.5 at start, so the first click lands
 * half a beat in, and beats() is where the audio is now, for the UI to follow.
 * process() allocates nothing and does a little per channel only while a
 * click rings.
 */
class Metronome {
public:
  // Beats counted before the first click; the UI animation starts from it too.
  static constexpr double kLeadInBeats = 0.5;

  void prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    click_ = makeClick(sampleRate);
    clickPosition_ = click_.size();
    rewind();
  }

  // Stopping rewinds the beats but lets a ringing click finish (no pop).
  void process(juce::AudioBuffer<float>& buffer, float bpm, float gain) {
    const bool running = bpm > 0.0f;
    if (!running) {
      rewind();
      if (!ringing()) return;
    }

    const double beatsPerSample = bpm / (60.0 * sampleRate_);
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      if (running) {
        if (beats_ >= nextClickBeat_) startClick();
        beats_ += beatsPerSample;
      }
      addClickSample(buffer, i, gain);
    }
  }

  double beats() const { return beats_; }

private:
  // Clear over a distorted tone without being shrill; it rings out before
  // it is cut.
  static constexpr double kClickSeconds = 0.07;
  static constexpr double kClickHz = 1500.0;
  static constexpr double kDecaySeconds = 0.01;
  static constexpr float kKnee = 0.7f;  // share of the headroom kept clean
  static constexpr float kClickLevel = 1.0f;

  static std::vector<float> makeClick(double sampleRate) {
    std::vector<float> click(static_cast<size_t>(kClickSeconds * sampleRate));
    for (size_t n = 0; n < click.size(); ++n) {
      const double t = static_cast<double>(n) / sampleRate;
      click[n] = kClickLevel * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * kClickHz * t) *
                                                  std::exp(-t / kDecaySeconds));
    }
    return click;
  }

  void rewind() {
    beats_ = -kLeadInBeats;
    nextClickBeat_ = 0.0;
  }

  bool ringing() const { return clickPosition_ < click_.size(); }

  void startClick() {
    clickPosition_ = 0;
    nextClickBeat_ += 1.0;
  }

  // The click fits in the headroom above the signal, so a boosted click never
  // pushes the output past full scale; the signal itself is left alone.
  void addClickSample(juce::AudioBuffer<float>& buffer, int index, float gain) {
    if (!ringing()) return;
    const float sample = click_[clickPosition_++] * gain;
    const float direction = sample < 0.0f ? -1.0f : 1.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
      float& out = buffer.getWritePointer(ch)[index];
      const float room = 1.0f - out * direction;
      if (room > 0.0f) out += direction * fitInto(std::abs(sample), room);
    }
  }

  // Linear up to the knee, then eases toward the room without reaching past it.
  static float fitInto(float level, float room) {
    const float knee = kKnee * room;
    if (level <= knee) return level;
    const float span = room - knee;
    return knee + span * std::tanh((level - knee) / span);
  }

  double sampleRate_ = 48000.0;
  std::vector<float> click_;
  size_t clickPosition_ = 0;
  double beats_ = -kLeadInBeats, nextClickBeat_ = 0.0;
};
