#pragma once
#include "ChainEffect.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cmath>

// Like the input PitchShift, splice a drifting tap at a waveform match. Both
// voices use the same history and lag estimate, but drift and splice separately.
// The chain owns bypass and wet/dry mix. No delay is added to its dry path.
class PitchEffects {
public:
  void prepare(ChainEffect effect, double rate) {
    reset();
    if (!(rate >= 8000.0 && rate <= 768000.0) ||
        (effect != ChainEffect::octaver && effect != ChainEffect::harmonizer &&
         effect != ChainEffect::whammy)) {
      kind = ChainEffect::none;
      history.setSize(0, 0);
      return;
    }

    kind = effect;
    sampleRate = rate;
    // Largest grain plus the correlation template, search time and FIR margins.
    int capacity = 1;
    while (capacity < 0.130 * rate + kTaps)
      capacity *= 2;
    mask = capacity - 1;
    history.setSize(2, capacity);
    static const KernelBank bank;
    kernels = &bank;
    stride = juce::jmax(1, juce::roundToInt(rate / 12000.0));
    scanFrames = juce::roundToInt(rate * 0.006);
    // Sample once per quarter millisecond, staggering the position within
    // each cell so a 2 kHz partial cannot put every observation at a zero.
    const int spacing = juce::roundToInt(rate * 0.00025);
    for (int i = 0; i < static_cast<int>(offsets.size()); ++i)
      offsets[static_cast<size_t>(i)] = i * spacing + (i * 13 % 17) * spacing / 17;
    window.reset(rate, 0.050);
    level.reset(rate, 0.012);
    for (auto& v : voices)
      v.shifted.reset(rate, 0.018);
  }

  void reset() noexcept {
    channels = head = valid = 0;
    lag = confidence = 0.0;
    search = {};
  }

  void process(juce::AudioBuffer<float>& buffer, const EffectParams& p) noexcept {
    const int count = juce::jmin(buffer.getNumChannels(), 2);
    if (kind == ChainEffect::none || count == 0 || buffer.getNumSamples() == 0)
      return;
    if (channels != count) {
      reset();
      channels = count;
    }

    const bool octave = kind == ChainEffect::octaver;
    const bool pedal = kind == ChainEffect::whammy;
    const double fine = limit(p.fxFine, -100, 100) * 0.01;
    double first = (octave ? 12 * std::round(limit(p.fxOctave, -2, 2))
                           : std::round(limit(p.fxSemitones, -24, 24))) + fine;
    if (pedal) {
      const auto from = limit(p.fxFrom, -24, 24);
      first = from + (limit(p.fxTo, -24, 24) - from) * limit(p.fxPedal, 0, 1);
    }
    const double span = sampleRate * 0.001 * limit(p.fxWindow, 20, 100);
    const double gain = pedal ? 0.0 : limit(octave ? p.fxUpper : p.fxBlend, 0, 1);
    if (valid == 0) {
      window.setCurrentAndTargetValue(span);
      level.setCurrentAndTargetValue(gain);
    } else {
      window.setTargetValue(span);
      level.setTargetValue(gain);
    }
    tune(voices[0], first, pedal ? limit(p.fxGlide, 5, 200) : 12.0);
    if (!pedal)
      tune(voices[1], (octave ? 12.0 : std::round(limit(p.fxSecond, -24, 24))) + fine, 12.0);

    auto* const* audio = buffer.getArrayOfWritePointers();
    auto* const* ring = history.getArrayOfWritePointers();
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      for (int ch = 0; ch < channels; ++ch) {
        const auto x = audio[ch][i];
        ring[ch][head] = std::isfinite(x) ? x : 0.0f;
        audio[ch][i] = 0.0f;
      }
      const auto width = window.getNextValue();
      const auto second = static_cast<float>(level.getNextValue());
      // A parked pedal needs valid input history when it moves, but no
      // waveform search while it is passing exact unison. Drop an unfinished
      // search because its reference will age out of the ring.
      if (pedal && first == 0.0 && voices[0].shifted.getCurrentValue() == 0.0f &&
          !voices[0].ratio.isSmoothing()) {
        if (search.next || lag != 0.0) {
          search = {};
          lag = confidence = 0.0;
        }
      } else {
        updateLag(width);
      }
      render(voices[0], width, octave ? 1.0f : 1.0f - second, audio, i);
      if (!pedal)
        render(voices[1], width, second, audio, i);
      head = (head + 1) & mask;
      valid = juce::jmin(valid + 1, mask);
    }
  }

  // Use the rendered ramps, not the knob targets. A pedal gliding back
  // to unison still has a shifted tail until the crossfade finishes.
  bool isAtUnison() const noexcept {
    const auto second = level.getCurrentValue();
    const bool firstDry = voices[0].shifted.getCurrentValue() == 0;
    if (kind == ChainEffect::harmonizer)
      return (second == 1 || firstDry) && (second == 0 || voices[1].shifted.getCurrentValue() == 0);
    return firstDry && second == 0;
  }

private:
  static double limit(float x, double lo, double hi) noexcept {
    return juce::jlimit(lo, hi, std::isfinite(x) ? static_cast<double>(x) : 0.0);
  }

  struct Voice {
    juce::SmoothedValue<double, juce::ValueSmoothingTypes::Multiplicative> ratio;
    juce::LinearSmoothedValue<float> shifted;
    int glide = 0;
    double delay = 0, jump = 0, fade = 0, correlation = 0;
  };

  void tune(Voice& v, double semitones, double glideMs) noexcept {
    const double ratio = std::exp2(semitones / 12.0);
    const int frames = juce::roundToInt(sampleRate * glideMs * 0.001);
    if (v.glide != frames) {
      const auto current = v.ratio.getCurrentValue();
      v.ratio.reset(frames);
      v.ratio.setCurrentAndTargetValue(current);
      v.glide = frames;
    }
    if (valid == 0) {
      v.ratio.setCurrentAndTargetValue(ratio);
      v.shifted.setCurrentAndTargetValue(ratio == 1.0 ? 0.0f : 1.0f);
      v.delay = ratio < 1.0 ? 0.001 * sampleRate : 0.21 * window.getCurrentValue() * ratio;
      v.jump = v.fade = 0.0;
    } else {
      v.ratio.setTargetValue(ratio);
    }
  }

  // Compare the channels as a pair so anti-phase stereo still has a useful
  // match. Sample a 16 ms template at a fixed cost even when oversampling.
  struct Search {
    int reference = 0, next = 0, last = 0, best = 0, candidates = 0, credit = 0;
    double score = -1.0;
  } search;

  double match(int distance) const noexcept {
    double xx = 0.0, xy = 0.0, yy = 0.0;
    for (int ch = 0; ch < channels; ++ch) {
      const auto* ring = history.getReadPointer(ch);
      for (int offset : offsets) {
        const int pos = search.reference - offset;
        const double x = ring[pos & mask], y = ring[(pos - distance) & mask];
        xx += x * x;
        xy += x * y;
        yy += y * y;
      }
    }
    return xy / (std::sqrt(xx * yy) + 1.0e-16);
  }

  // Sweep over candidate jumps incrementally, taking about 6 ms per scan.
  // Both the reference and the oldest candidate remain inside the ring for
  // the entire scan. A reset invalidates all prior audio in constant time.
  void updateLag(double width) noexcept {
    if (search.next == 0) {
      const int last = static_cast<int>(0.81 * width);
      if (valid < last + stride + offsets.back())
        return;
      search.reference = head;
      search.next = static_cast<int>(0.25 * width);
      search.last = last;
      search.candidates = (last - search.next) / stride + 1;
      search.credit = 0;
      search.score = -1.0;
    }
    search.credit += search.candidates;
    while (search.credit >= scanFrames) {
      search.credit -= scanFrames;
      const double r = match(search.next);
      // Favour longer jumps for similar matches to splice less often on chords.
      const double score = (r - 1.0) / search.next;
      if (score > search.score) {
        search.score = score;
        search.best = search.next;
      }
      search.next += stride;
    }
    if (search.next <= search.last)
      return;

    // A sub-sample peak keeps fractional periods in tune across many joins.
    const double left = match(search.best - stride);
    const double centre = match(search.best);
    const double right = match(search.best + stride);
    const double curve = 2.0 * centre - left - right;
    const double offset = curve > 1.0e-12 ? 0.5 * (right - left) / curve : 0.0;
    lag = search.best + stride * juce::jlimit(-1.0, 1.0, offset);
    confidence = juce::jlimit(0.0, 1.0, centre);
    search.next = 0;
  }

  // Windowed sinc interpolation with a narrower passband on upshifts. Build
  // once in prepare. Interpolate both phase and cutoff during pedal sweeps.
  static constexpr int kTaps = 24, kPhases = 32, kBands = 13;
  struct KernelBank {
    float data[kBands + 1][kPhases + 1][kTaps]{};
    KernelBank() {
      constexpr auto pi = juce::MathConstants<double>::pi;
      for (int band = 0; band <= kBands; ++band) {
        const double cutoff = 0.94 / (1.0 + 0.25 * band);
        for (int phase = 0; phase <= kPhases; ++phase) {
          auto& row = data[band][phase];
          double sum = 0.0;
          for (int t = 0; t < kTaps; ++t) {
            const double x = pi * (t + 1 - kTaps / 2 - static_cast<double>(phase) / kPhases);
            const double sinc = x == 0.0 ? cutoff : std::sin(x * cutoff) / x;
            const double weight = 0.5 + 0.5 * std::cos(x * 2.0 / kTaps);
            row[t] = static_cast<float>(sinc * weight);
            sum += row[t];
          }
          for (auto& tap : row)
            tap /= static_cast<float>(sum);
        }
      }
    }
  };

  void addTap(double delay, double ratio, float gain, float* const* audio, int frame) const noexcept {
    // A pedal reversal during a splice can push the incoming tap forward.
    // Never let even its leading FIR coefficient reach unwritten samples.
    delay = juce::jmax(static_cast<double>(kTaps / 2), delay);
    const auto n = static_cast<int>(delay);
    const double phase = (delay - n) * kPhases;
    const int p = static_cast<int>(phase);
    const auto f = static_cast<float>(phase - p);
    const double band = juce::jlimit(0.0, static_cast<double>(kBands), 4.0 * (ratio - 1.0));
    const int b = juce::jmin(kBands - 1, static_cast<int>(band));
    const auto g = static_cast<float>(band - b);
    const auto& lo = kernels->data[b];
    const auto& hi = kernels->data[b + 1];
    const int first = n + 1 - kTaps / 2;
    const int length = juce::jmin(kTaps, valid - first + 1);
    // Stereo shares the fractional phase and anti-aliasing kernel.
    const auto* left = history.getReadPointer(0);
    const auto* right = history.getReadPointer(1);
    float l = 0.0f, r = 0.0f;
    for (int t = 0; t < length; ++t) {
      const float a = lo[p][t] + f * (lo[p + 1][t] - lo[p][t]);
      const float c = hi[p][t] + f * (hi[p + 1][t] - hi[p][t]);
      const float k = a + g * (c - a);
      const auto pos = (head - first - t) & mask;
      l += k * left[pos];
      if (channels == 2)
        r += k * right[pos];
    }
    audio[0][frame] += gain * l;
    if (channels == 2)
      audio[1][frame] += gain * r;
  }

  void render(Voice& v, double width, float levelGain, float* const* audio, int frame) noexcept {
    const double ratio = v.ratio.getNextValue();
    const double drift = 1.0 - ratio;
    // At rest unison is sample-aligned with the chain. Crossfade only after
    // the glide back reaches unity so the pitched tail is still audible.
    v.shifted.setTargetValue(ratio == 1.0 && !v.ratio.isSmoothing() ? 0.0f : 1.0f);
    // A downward move can start beside the dry tap and travel into the
    // history. Upward bends need more runway before their first splice.
    if (ratio < 1.0 && v.shifted.getCurrentValue() == 0.0f)
      v.delay = kTaps / 2;
    const auto shift = v.shifted.getNextValue();
    if (shift < 1.0f)
      for (int ch = 0; ch < channels; ++ch)
        audio[ch][frame] += levelGain * (1.0f - shift) * history.getSample(ch, head);
    if (shift == 0.0f) {
      v.delay = 0.21 * width;
      v.jump = v.fade = 0.0;
      return;
    }

    // Both taps advance at the same ratio. Only move to a new lag by fading
    // to it, including when a shorter window puts a tap outside the new range.
    const bool toPast = drift < 0.0 && v.delay <= 0.15 * width;
    const bool toPresent = v.delay > width || (drift > 0.0 && v.delay >= 0.85 * width);
    if (v.jump == 0.0 && (toPast || toPresent)) {
      const bool ready = lag >= 0.23 * width && lag <= 0.82 * width;
      const double distance =
          ready ? lag : juce::jlimit(0.23 * width, 0.67 * width, static_cast<double>(valid));
      v.jump = toPast ? distance : -distance;
      v.correlation = ready ? confidence : 0.0;
      v.fade = 0.0;
    }

    const float gain = levelGain * shift;
    if (v.jump != 0.0) {
      // Limit drift over the whole join to 13% of the window, even while
      // the pedal moves. Compensate for power lost on less periodic material.
      v.fade += juce::jmax(1.0 / (0.020 * sampleRate), std::abs(drift) / (0.13 * width));
      if (v.fade >= 1.0) {
        v.delay += v.jump;
        v.jump = 0.0;
      } else if (gain > 0.0f) {
        const double x = v.fade * v.fade * (3.0 - 2.0 * v.fade);
        const double power = 1.0 - 2.0 * x * (1.0 - x) * (1.0 - v.correlation);
        const auto normal = gain / static_cast<float>(std::sqrt(power));
        addTap(v.delay, ratio, normal * static_cast<float>(1.0 - x), audio, frame);
        addTap(v.delay + v.jump, ratio, normal * static_cast<float>(x), audio, frame);
      }
    }
    if (v.jump == 0.0 && gain > 0.0f)
      addTap(v.delay, ratio, gain, audio, frame);
    v.delay = juce::jmax(static_cast<double>(kTaps / 2), v.delay + drift);
  }

  ChainEffect kind = ChainEffect::none;
  double sampleRate = 0.0;
  std::array<Voice, 2> voices;
  juce::LinearSmoothedValue<double> window, level;
  juce::AudioBuffer<float> history;
  const KernelBank* kernels = nullptr;
  int channels = 0, head = 0, valid = 0, mask = 0, stride = 1, scanFrames = 1;
  std::array<int, 64> offsets{};
  double lag = 0, confidence = 0;
};
