#pragma once
#include "ChainEffect.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cmath>
#include <vector>

// Wet only. The first reflection follows predelay by 2 ms. Separate stereo
// all-pass cascades supply the early field and feed an eight-line feedback
// delay network (FDN). Only prepare() allocates, even at 16x chain rate.
class ReverbEffect {
public:
  void prepare(double rate) {
    reset();
    sampleRate = rate >= 8000.0 && rate <= 768000.0 ? rate : 0.0;
    if (sampleRate == 0.0)
      return;
    fade.reset(sampleRate, 0.025);
    phaseStep = {0.21 / sampleRate, 0.29 / sampleRate};
    drift = kDriftMs * 0.001 * sampleRate;
    for (size_t c = 0; c < inputs.size(); ++c) {
      inputs[c].pre.prepare(samples(200.0 + kFirstMs));
      for (size_t i = 0; i < inputs[c].diffusers.size(); ++i)
        inputs[c].diffusers[i].prepare(samples(kDiffusionMs[c][i]));
    }
    for (size_t i = 0; i < lines.size(); ++i)
      lines[i].prepare(samples(kLineMs[i] + kDriftMs) + 2);
  }

  // Invalidate all taps without clearing the delay memory on the audio thread.
  void reset() noexcept {
    channels = 0;
    for (auto& input : inputs) {
      input.pre.reset();
      input.bass = 0.0f;
      for (auto& stage : input.diffusers)
        stage.reset();
    }
    for (auto& line : lines)
      line.reset();
    damped.fill(0.0f);
    phase = {0.0, 0.37};
  }

  void process(juce::AudioBuffer<float>& buffer, const EffectParams& p) noexcept {
    const int count = juce::jmin(buffer.getNumChannels(), 2);
    if (sampleRate == 0.0 || count == 0 || buffer.getNumSamples() == 0)
      return;

    const Controls requested{clamp(p.fxPredelay, 0.0f, 200.0f), clamp(p.fxSize, 0.0f, 1.0f),
                             clamp(p.fxDecay, 0.3f, 12.0f), clamp(p.fxDamping, 900.0f, 18000.0f),
                             clamp(p.fxLowCut, 20.0f, 1500.0f), clamp(p.fxWidth, 0.0f, 1.0f)};
    if (channels != count) {
      reset();
      channels = count;
      previous = current = tune(requested);
      fade.setCurrentAndTargetValue(1.0f);
    }

    bool pending = requested != current.controls;
    auto* left = buffer.getWritePointer(0);
    auto* right = count == 2 ? buffer.getWritePointer(1) : nullptr;
    for (int frame = 0; frame < buffer.getNumSamples(); ++frame) {
      // Crossfade fixed taps instead of pitch-shifting the tail on size or
      // predelay edits. Finish the fade before accepting the latest controls.
      if (pending && !fade.isSmoothing()) {
        previous = current;
        current = tune(requested);
        fade.setCurrentAndTargetValue(0.0f);
        fade.setTargetValue(1.0f);
        pending = false;
      }
      const float t = static_cast<float>(fade.getNextValue());
      const float highPass = blend(previous.highPass, current.highPass, t);
      const float earlyL = diffuse(inputs[0], left[frame], highPass, t);
      const float earlyR = diffuse(inputs[1], right ? right[frame] : left[frame], highPass, t);
      const auto late = tank(earlyL, earlyR, t);
      const float l = 0.36f * earlyL + 0.85f * late[2];
      const float r = 0.36f * earlyR + 0.85f * late[5];
      const float mid = (l + r) * 0.5f;
      const float width = blend(previous.controls.width, current.controls.width, t);
      const float side = (l - r) * (0.5f * width);
      left[frame] = right ? mid + side : mid;
      if (right)
        right[frame] = mid - side;
    }
  }

private:
  static constexpr double kFirstMs = 2.0;
  static constexpr double kDriftMs = 0.38;
  static constexpr double kDiffusionMs[2][5] = {{0.71, 1.93, 3.17, 5.89, 8.53},
                                                {0.97, 1.43, 3.79, 4.93, 9.41}};
  static constexpr double kLineMs[] = {19.31, 23.71, 28.27, 32.23, 37.83, 43.73, 49.19, 57.19};
  using Field = std::array<float, 8>;

  static float clamp(float x, float lo, float hi) noexcept {
    return std::isfinite(x) ? juce::jlimit(lo, hi, x) : lo;
  }

  static float blend(float a, float b, float t) noexcept { return (1.0f - t) * a + t * b; }

  struct Delay {
    std::vector<float> data;
    int head = 0, valid = 0;

    void prepare(int length) { data.resize(static_cast<size_t>(length)); }
    int length() const noexcept { return static_cast<int>(data.size()); }
    void reset() noexcept { head = valid = 0; }

    void push(float x) noexcept {
      data[static_cast<size_t>(head)] = x;
      if (++head == length())
        head = 0;
      valid = juce::jmin(valid + 1, length());
    }

    float read(int lag) const noexcept {
      if (lag > valid)
        return 0.0f;
      const int index = head - lag;
      return data[static_cast<size_t>(index < 0 ? index + length() : index)];
    }

    float tap(int from, int to, float t) const noexcept {
      const float next = read(to);
      return t == 1.0f || from == to ? next : blend(read(from), next, t);
    }
  };

  struct Input {
    Delay pre;
    std::array<Delay, 5> diffusers;
    float bass = 0.0f;
  };

  struct Controls {
    float predelay, size, decay, damping, lowCut, width;
    bool operator==(const Controls&) const = default;
  };

  struct Room {
    Controls controls;
    int onset;
    float highPass, lowPass;
    std::array<int, 8> lag;
    Field gain, drive;
  };

  int samples(double ms) const noexcept { return static_cast<int>(0.001 * sampleRate * ms + 0.5); }

  Room tune(Controls c) const noexcept {
    Room room{};
    room.controls = c;
    room.onset = samples(c.predelay + kFirstMs);
    // Match the digital -3 dB corners at every chain rate. A simple
    // exponential pole would never reach -3 dB at the highest damping setting.
    const double scale = juce::MathConstants<double>::pi / sampleRate;
    const double hp = std::tan(scale * c.lowCut);
    const double lp = std::sin(scale * juce::jmin<double>(c.damping, sampleRate * 0.5));
    room.highPass = static_cast<float>(2.0 * hp / (1.0 + hp));
    room.lowPass = static_cast<float>(2.0 * lp / (lp + std::sqrt(1.0 + lp * lp)));
    for (size_t i = 0; i < lines.size(); ++i) {
      room.lag[i] = samples(kLineMs[i] * (0.4 + 0.6 * c.size));
      // Each path loses 60 dB per decay time, irrespective of room size.
      // Normalize excitation for the energy accumulated on repeated passes.
      const double seconds = room.lag[i] / sampleRate;
      const double g = std::pow(0.001, seconds / c.decay);
      room.gain[i] = static_cast<float>(g);
      room.drive[i] = static_cast<float>(std::sqrt(1.0 - g * g));
    }
    return room;
  }

  float diffuse(Input& input, float x, float highPass, float t) noexcept {
    // Keep corrupt samples out of the recursive sections, including finite
    // values close to float overflow. Leave ample headroom above full scale.
    x = std::isfinite(x) ? juce::jlimit(-64.0f, 64.0f, x) : 0.0f;
    const float high = (1.0f - 0.5f * highPass) * (x - input.bass);
    input.bass += highPass * (x - input.bass);
    x = input.pre.tap(previous.onset, current.onset, t);
    input.pre.push(high);
    constexpr float gains[] = {0.68f, -0.66f, 0.65f, -0.62f, 0.59f};
    for (size_t i = 0; i < input.diffusers.size(); ++i) {
      auto& stage = input.diffusers[i];
      const float y = stage.read(stage.length()) - gains[i] * x;
      stage.push(x + gains[i] * y);
      x = y;
    }
    return x;
  }

  // Gently detune two lines at unrelated rates to break up ringing modes.
  // Linear interpolation is non-amplifying inside the feedback loop.
  float readLine(size_t i, float t) noexcept {
    const int from = previous.lag[i], to = current.lag[i];
    if (i >= phase.size())
      return lines[i].tap(from, to, t);
    const double triangle = std::abs(phase[i] * 4.0 - 2.0) - 1.0;
    phase[i] += phaseStep[i];
    if (phase[i] >= 1.0)
      phase[i] -= 1.0;
    const double offset = triangle * (1.5 - 0.5 * triangle * triangle) * drift;
    const int n = static_cast<int>(std::floor(offset));
    return blend(lines[i].tap(from + n, to + n, t), lines[i].tap(from + n + 1, to + n + 1, t),
                 static_cast<float>(offset - n));
  }

  Field tank(float l, float r, float t) noexcept {
    Field field;
    const float lp = blend(previous.lowPass, current.lowPass, t);
    for (size_t i = 0; i < lines.size(); ++i) {
      damped[i] += lp * (readLine(i, t) - damped[i]);
      field[i] = damped[i];
    }
    // The normalized Hadamard matrix and cyclic permutation conserve energy.
    // Only the delay gains and low-pass filters attenuate the static loop.
    for (size_t stride = 1; stride < field.size(); stride *= 2) {
      for (size_t base = 0; base < field.size(); base += stride * 2) {
        for (size_t j = base; j < base + stride; ++j) {
          const float a = field[j], b = field[j + stride];
          field[j] = a + b;
          field[j + stride] = a - b;
        }
      }
    }
    for (auto& value : field)
      value *= 0.35355339f;  // 1 / sqrt(8)
    for (size_t i = 0; i < lines.size(); ++i) {
      const float feedback = blend(previous.gain[i], current.gain[i], t);
      const float drive = blend(previous.drive[i], current.drive[i], t);
      const float excitation = (i % 2 == 0 ? l : r) * (i < 4 ? drive : -drive);
      lines[i].push(excitation + feedback * field[(i + 3) % field.size()]);
    }
    return field;
  }

  double sampleRate = 0.0, drift = 0.0;
  int channels = 0;
  std::array<Input, 2> inputs;
  std::array<Delay, 8> lines;
  std::array<double, 2> phase{}, phaseStep{};
  Field damped{};
  Room current{}, previous{};
  juce::LinearSmoothedValue<double> fade;
};
