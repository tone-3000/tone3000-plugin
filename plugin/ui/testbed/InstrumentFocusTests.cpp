// Synthetic recordings exercise the offline estimator and the WAV that
// would reach Search by Audio, without opening files or making requests.
#include "services/AudioClip.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace t3k::ui::testbed {

namespace {
using Samples = std::vector<float>;
constexpr int kRate = AudioClip::kSampleRate;

float tone(double hz, int i, int rate = kRate) {
  return static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * hz * i / rate));
}

// Project one full second onto both phases of an integer-Hz tone.
double amplitude(const Samples& samples, double hz) {
  if (samples.size() < kRate) return 0;
  const size_t start = (samples.size() - kRate) / 2;
  double real = 0, imag = 0;
  for (size_t i = 0; i < kRate; ++i) {
    const double phase = juce::MathConstants<double>::twoPi * hz * static_cast<double>(i) / kRate;
    real += samples[start + i] * std::cos(phase);
    imag += samples[start + i] * std::sin(phase);
  }
  return 2.0 * std::hypot(real, imag) / kRate;
}

float rms(const Samples& samples, size_t start, size_t count) {
  double sum = 0;
  for (size_t i = start; i < start + count; ++i) sum += samples[i] * samples[i];
  return static_cast<float>(std::sqrt(sum / static_cast<double>(count)));
}

// A centred bass and voice with a guitar in the left channel. The voice
// and guitar are equally loud in the mono fold and in the same register.
juce::MemoryBlock stereoMix() {
  constexpr int rate = 44100;
  juce::AudioBuffer<float> mix(2, 2 * rate);
  for (int i = 0; i < mix.getNumSamples(); ++i) {
    const float centre = 0.2f * tone(55, i, rate) + 0.15f * tone(196, i, rate);
    mix.setSample(0, i, centre + 0.3f * tone(247, i, rate));
    mix.setSample(1, i, centre);
  }
  juce::MemoryBlock wav;
  juce::WavAudioFormat format;
  std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::MemoryOutputStream>(wav, false);
  auto options = juce::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(2).withBitsPerSample(24);
  auto writer = format.createWriterFor(out, options);
  if (!writer || !writer->writeFromAudioSampleBuffer(mix, 0, mix.getNumSamples())) return {};
  writer.reset();
  return wav;
}

Samples decode(const AudioClip& clip) {
  juce::WavAudioFormat format;
  std::unique_ptr<juce::AudioFormatReader> reader(
      format.createReaderFor(new juce::MemoryInputStream(clip.wav, false), true));
  if (!reader || reader->numChannels != 1 || reader->sampleRate != kRate || reader->bitsPerSample != 24)
    return {};
  Samples result(static_cast<size_t>(reader->lengthInSamples));
  auto* channel = result.data();
  if (!reader->read(&channel, 1, 0, static_cast<int>(result.size()))) return {};
  return result;
}

struct InstrumentFocusTests : juce::UnitTest {
  InstrumentFocusTests() : juce::UnitTest("InstrumentFocus", "ui") {}

  void runTest() override {
    beginTest("the default WAV and explicit full mix are identical to the original mono PCM");
    Samples dry(2 * kRate);
    for (size_t i = 0; i < dry.size(); ++i) dry[i] = i % 3 == 0 ? 0.25f : -0.125f;
    const auto original = AudioClip::encodeWav24(dry);
    const auto input = [](const juce::MemoryBlock& wav) {
      return std::make_unique<juce::MemoryInputStream>(wav, false);
    };
    const auto implicit = AudioClip::read(input(original), "dry.wav");
    const auto explicitMix = AudioClip::read(input(original), "dry.wav", InstrumentFocus::fullMix);
    expect(implicit && explicitMix && implicit->wav == original && explicitMix->wav == original);

    beginTest("both focused WAVs keep duration, silence and the original size limit");
    const auto silence = AudioClip::encodeWav24(Samples(2 * kRate));
    const auto tooLong = AudioClip::encodeWav24(Samples(31 * 8000), 8000);
    for (const auto focus : {InstrumentFocus::bass, InstrumentFocus::guitar}) {
      const auto clip = AudioClip::read(input(silence), "silence.wav", focus);
      expect(clip && clip->wav == silence && clip->peaks == Samples(AudioClip::kWaveformBars));
      expect(!AudioClip::read(input(tooLong), "too-long.wav", focus));
    }

    beginTest("a mono bass retains its third harmonic while a simultaneous guitar comes forward separately");
    Samples mix(2 * kRate);
    for (int i = 0; i < 2 * kRate; ++i)
      mix[static_cast<size_t>(i)] = 0.2f * tone(55, i) + 0.1f * tone(165, i) + 0.2f * tone(247, i);
    auto bass = mix;
    auto guitar = mix;
    expect(applyInstrumentFocus(bass, {}, InstrumentFocus::bass));
    expect(applyInstrumentFocus(guitar, {}, InstrumentFocus::guitar));
    expect(amplitude(bass, 55) > 0.14 && amplitude(bass, 165) > 0.06);
    expect(amplitude(bass, 247) < 0.04);
    expect(amplitude(guitar, 247) > 0.14 && amplitude(guitar, 55) < 0.03);
    expect(amplitude(guitar, 165) < 0.04, "reduce an overtone in the guitar passband");

    beginTest("dual mono stays centred and turning the recording down preserves the estimate");
    auto quiet = mix;
    for (auto& sample : quiet) sample *= 0.25f;
    expect(applyInstrumentFocus(quiet, Samples(quiet.size()), InstrumentFocus::guitar));
    expect(quiet.size() == guitar.size());
    float error = 0;
    for (size_t i = 0; i < std::min(quiet.size(), guitar.size()); ++i)
      error = std::max(error, std::abs(quiet[i] * 4 - guitar[i]));
    expect(error < 0.0001f);

    beginTest("the 44.1 kHz stereo upload favours the panned guitar over a centred voice");
    const auto stereo = stereoMix();
    const auto clip = AudioClip::read(input(stereo), "stage.wav", InstrumentFocus::guitar);
    expect(static_cast<bool>(clip), clip.error);
    if (clip) {
      const auto samples = decode(*clip);
      expect(samples.size() == 2 * kRate && clip->seconds == 2.0);
      expect(amplitude(samples, 247) > 0.10);
      expect(amplitude(samples, 247) > 3.0 * amplitude(samples, 196));
      expect(amplitude(samples, 55) < 0.02);
      const auto peaks = AudioClip::waveformPeaks(samples);
      expect(clip->peaks.size() == peaks.size());
      for (size_t i = 0; i < std::min(peaks.size(), clip->peaks.size()); ++i)
        expectWithinAbsoluteError(clip->peaks[i], peaks[i], 0.0001f);
    }

    beginTest("a guitar in opposite polarity survives mono cancellation without tapering either end");
    Samples mid(2 * kRate + 117), side(mid.size());
    for (size_t i = 0; i < side.size(); ++i) side[i] = 0.3f * tone(330, static_cast<int>(i));
    expect(applyInstrumentFocus(mid, side, InstrumentFocus::guitar));
    expect(mid.size() == side.size());
    if (mid.size() == side.size()) {
      expect(amplitude(mid, 330) > 0.2);
      expect(rms(mid, 0, 2400) > 0.13f);
      expect(rms(mid, mid.size() - 2400, 2400) > 0.13f);
      expect(std::all_of(mid.begin(), mid.end(), [](float v) { return std::isfinite(v) && std::abs(v) <= 1; }));
    }

    beginTest("a brief drum-like burst drops below the sustained guitar");
    Samples struck(2 * kRate);
    juce::Random random(712);
    for (int i = 0; i < 2 * kRate; ++i) {
      const float hit = i >= kRate && i < kRate + 960 ? 0.5f * (2 * random.nextFloat() - 1) : 0.0f;
      struck[static_cast<size_t>(i)] = 0.12f * tone(330, i) + hit;
    }
    const float before = rms(struck, kRate, 960);
    expect(applyInstrumentFocus(struck, {}, InstrumentFocus::guitar));
    expect(amplitude(struck, 330) > 0.08);
    expect(rms(struck, kRate, 960) < 0.5f * before);

    beginTest("invalid float samples cannot poison the rest of the recording");
    mix[12] = std::numeric_limits<float>::max();
    mix[13] = std::numeric_limits<float>::quiet_NaN();
    mix[14] = std::numeric_limits<float>::infinity();
    expect(applyInstrumentFocus(mix, {}, InstrumentFocus::bass));
    expect(std::all_of(mix.begin(), mix.end(), [](float v) { return std::isfinite(v) && std::abs(v) <= 1; }));
    expect(amplitude(mix, 55) > 0.05);
  }
};

InstrumentFocusTests instrumentFocusTests;
}  // namespace
}  // namespace t3k::ui::testbed
