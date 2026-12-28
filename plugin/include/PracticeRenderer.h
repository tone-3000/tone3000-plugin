#pragma once

#include "PracticePlayer.h"
#include <algorithm>
#include <cmath>

namespace t3k::practice {

constexpr int kMaxRate = 192000;
constexpr int kMaxHop = kMaxRate / 50;

struct Packet {
  float audio[2][kMaxHop];
  unsigned generation;
  double start, step;
  int speed, frames;
  bool last;
};

// Waveform-similarity overlap-add. One shared alignment for both channels
// preserves the stereo image. The analysis cursor follows tempo, while
// resampling within each grain sets pitch independently. Worker thread only.
class Renderer {
public:
  void reset(const juce::AudioBuffer<float>& input, double inputRate, int outputRate,
             PracticePlayer::Settings options, double seconds) {
    source = &input;
    rate = inputRate;
    settings = options;
    output = outputRate;
    hop = output / 50;
    start = settings.loop ? settings.a * rate : 0;
    end = settings.loop ? settings.b * rate : input.getNumSamples();
    cursor = seconds * rate;
    stride = std::exp2(settings.semitones / 12.0) * rate / output;
    buildKernel();
    resetOverlap();
  }

  bool render(Packet& packet) {
    if (cursor >= end) {
      if (!settings.loop) return false;
      cursor = start;
      if (settings.trainer) settings.speed = std::min(settings.speed + 5, 100);
      resetOverlap();
    }

    const double advance = (settings.speed / 100.0) * rate / output;
    packet.frames = std::clamp(static_cast<int>(std::ceil((end - cursor) / advance)), 1, hop);
    packet.start = cursor / rate;
    packet.step = advance / rate;
    packet.speed = settings.speed;
    const bool direct = settings.semitones == 0 && settings.speed == 100;
    const auto origin = direct ? cursor : align(advance);
    for (int i = 0; i < packet.frames; ++i) {
      const auto pos = origin + i * stride;
      const float weight = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::pi * i / hop);
      const auto distance = std::min(played + i, (end - cursor) / advance - i);
      const auto fade = static_cast<float>(std::clamp(distance / (0.003 * output), 0.0, 1.0));
      for (int c = 0; c < 2; ++c) {
        const float value = sample(c, pos);
        const float mixed = !overlap ? value : tail[c][i] + weight * (value - tail[c][i]);
        packet.audio[c][i] = mixed * fade;
        if (!direct) tail[c][i] = sample(c, pos + hop * stride);
      }
    }
    reduce(packet);
    overlap = !direct;
    cursor += packet.frames * advance;
    if (end - cursor < 1e-5) cursor = end;
    played += packet.frames;
    packet.last = !settings.loop && cursor >= end;
    return true;
  }

private:
  // Polyphase windowed sinc with a lower cutoff for upward transposition
  // or playback on a device with a lower sample rate than the track.
  static constexpr int kRadius = 16, kPhases = 128;
  float kernel[kPhases][kRadius * 2];
  void buildKernel() {
    const double cutoff = std::min(1.0, 1.0 / stride);
    const auto pi = juce::MathConstants<double>::pi;
    for (int p = 0; p < kPhases; ++p) {
      double sum = 0;
      for (int t = 0; t < 2 * kRadius; ++t) {
        const double x = t - kRadius + 1 - static_cast<double>(p) / kPhases;
        const double sinc = x == 0 ? cutoff : std::sin(pi * cutoff * x) / (pi * x);
        const double coefficient = sinc * (0.5 + 0.5 * std::cos(pi * x / kRadius));
        kernel[p][t] = static_cast<float>(coefficient);
        sum += coefficient;
      }
      for (auto& coefficient : kernel[p]) coefficient /= static_cast<float>(sum);
    }
  }

  float sample(int channel, double pos) const {
    const auto base = static_cast<int>(pos);
    if (pos < start || pos >= end || base >= source->getNumSamples()) return 0;
    const auto* data = source->getReadPointer(channel);
    if (stride == 1 && base == pos) return data[base];
    const auto* weights = kernel[static_cast<int>((pos - base) * kPhases)];
    const auto first = base - kRadius + 1;
    float sum = 0;
    for (int t = 0; t < kRadius * 2; ++t) {
      const int i = first + t;
      if (i >= start && i < end && i < source->getNumSamples()) sum += weights[t] * data[i];
    }
    return sum;
  }

  // Match a sparse set of samples against the preceding tail. A coarse
  // pass limits the work even at 192 kHz, then refine at sample resolution.
  double align(double advance) const {
    // At playback start, seek or loop restart there is no tail to align.
    // Offsetting this grain would skip the attack when pitching down.
    if (!overlap) return cursor;
    const double latest = std::max(start, end - hop * stride);
    const double target = std::clamp(cursor - hop * (stride - advance), start, latest);
    double best = target, score = -2;
    const int radius = static_cast<int>(0.008 * rate);
    const int coarse = std::max(1, static_cast<int>(rate / 12000));
    const auto test = [&](double position) {
      if (position < start || position > latest) return;
      double dot = 0, power = 1e-10;
      for (int i = 0; i < hop; i += std::max(1, hop / 80)) {
        const int index = static_cast<int>(position + i * stride);
        if (index >= end || index >= source->getNumSamples()) break;
        for (int c = 0; c < 2; ++c) {
          const float value = source->getReadPointer(c)[index];
          dot += value * tail[c][i];
          power += value * value;
        }
      }
      const double match = dot / std::sqrt(power);
      if (match > score) {
        best = position;
        score = match;
      }
    };
    test(target);
    for (int d = -radius; d <= radius; d += coarse) test(target + d);
    const auto centre = best;
    for (int d = 1 - coarse; d < coarse; ++d) test(centre + d);
    return best;
  }

  void resetOverlap() {
    overlap = false;
    played = 0;
    low[0] = low[1] = high = 0;
  }

  void reduce(Packet& packet) {
    if (settings.reduction == PracticePlayer::Reduction::none) return;
    const auto coefficient = [&](float hz) {
      return 1.0f - std::exp(-juce::MathConstants<float>::twoPi * hz / output);
    };
    const float bass = coefficient(200), treble = coefficient(3800);
    for (int i = 0; i < packet.frames; ++i) {
      if (settings.reduction == PracticePlayer::Reduction::bass) {
        for (int c = 0; c < 2; ++c) {
          auto& x = packet.audio[c][i];
          low[c] += bass * (x - low[c]);
          x -= low[c];
        }
      } else {
        const float mid = 0.5f * (packet.audio[0][i] + packet.audio[1][i]);
        low[0] += bass * (mid - low[0]);
        high += treble * (mid - high);
        const float cut = 0.88f * (high - low[0]);
        for (auto& channel : packet.audio) channel[i] -= cut;
      }
    }
  }

  const juce::AudioBuffer<float>* source = nullptr;
  PracticePlayer::Settings settings;
  int hop = 0, output = 0;
  double rate = 0, start = 0, end = 0, cursor = 0, stride = 0, played = 0;
  bool overlap = false;
  float tail[2][kMaxHop], low[2]{}, high = 0;
};

}  // namespace t3k::practice
