#include "EqMatch.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

#include "EqMath.h"

namespace t3k::ui::match {

namespace {
constexpr size_t kBins = std::tuple_size_v<Spectrum>;
constexpr double kBassLimitHz = 120;
double frequency(size_t bin) { return eq::normToFreq((static_cast<double>(bin) + 0.5) / kBins); }
}  // namespace

Result<Spectrum> reference(const juce::URL& url) {
  const auto error = Result<Spectrum>::fail("Choose a local mono or stereo recording of at least one second.");
  if (!url.isLocalFile()) return error;
#if JUCE_IOS
  auto stream = url.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress));
#else
  auto stream = url.getLocalFile().createInputStream();
#endif
  if (!stream) return error;
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::move(stream)));
  if (!reader || reader->numChannels == 0 || reader->numChannels > 2) return error;
  const auto rate = reader->sampleRate;
  if (!(rate >= 8000 && rate <= 192000) || reader->lengthInSamples < juce::roundToInt(rate)) return error;
  const int count = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, juce::roundToInt(rate * 12)));
  juce::AudioBuffer<float> data(static_cast<int>(reader->numChannels), count);
  if (!reader->read(data.getArrayOfWritePointers(), data.getNumChannels(), 0, count)) return error;
  return analyse(data, rate);
}

Result<Spectrum> analyse(const juce::AudioBuffer<float>& input, double rate) {
  const auto error = Result<Spectrum>::fail("Too little signal. Try a louder, more varied passage.");
  if (!(rate >= 8000 && rate <= 1536000) || input.getNumChannels() == 0) return error;
  // Keep the resolution close to 10 Hz even in an oversampled chain.
  int order = 11;
  while (order < 16 && rate / (1 << order) > 12) ++order;
  const int size = 1 << order;
  if (input.getNumSamples() < size) return error;
  juce::dsp::FFT fft(order);
  juce::dsp::WindowingFunction<float> window(static_cast<size_t>(size), juce::dsp::WindowingFunction<float>::hann);
  std::vector<float> work(static_cast<size_t>(2 * size));
  std::vector<double> power(static_cast<size_t>(size / 2 + 1));
  int voiced = 0;
  for (int start = 0; start + size <= input.getNumSamples(); start += size / 2) {
    bool active = false;
    for (int channel = 0; channel < input.getNumChannels(); ++channel) {
      const auto* samples = input.getReadPointer(channel, start);
      double sum = 0;
      for (int i = 0; i < size; ++i) {
        const double x = samples[i];
        if (!std::isfinite(x)) return error;
        sum += x * x;
      }
      if (sum / size < 1.0e-8) continue;  // -80 dBFS
      active = true;
      std::copy_n(samples, size, work.begin());
      window.multiplyWithWindowingTable(work.data(), static_cast<size_t>(size));
      fft.performFrequencyOnlyForwardTransform(work.data(), true);
      for (size_t i = 1; i < power.size(); ++i) power[i] += static_cast<double>(work[i]) * work[i];
    }
    if (active) ++voiced;
  }
  if (voiced * (size / 2) < rate * 0.25) return error;
  // Average the power of both channels so opposite-polarity content survives.
  // Narrow LF bins use the nearest transform bin. Never extend above Nyquist.
  Spectrum result{};
  const double spacing = rate / size;
  for (size_t i = 0; i < kBins; ++i) {
    if (frequency(i) >= rate * 0.48) continue;
    const int first = std::max(1, juce::roundToInt(eq::normToFreq(static_cast<double>(i) / kBins) / spacing));
    const int end = std::min(size / 2 + 1, std::max(first + 1,
        juce::roundToInt(eq::normToFreq(static_cast<double>(i + 1) / kBins) / spacing)));
    for (int j = first; j < end; ++j) result[i] += power[static_cast<size_t>(j)] / (end - first);
  }
  const double peak = *std::max_element(result.begin(), result.end());
  if (!(peak > 0) || !std::isfinite(peak)) return error;
  for (auto& db : result) db = 10 * std::log10(std::max(db / peak, 1.0e-12));
  return Result<Spectrum>::ok(result);
}

Result<EqMatchCapture::Changes> fit(const Spectrum& target, const Spectrum& source,
                                    const std::vector<EqBand>& bands, double rate, Options options) {
  using Reply = Result<EqMatchCapture::Changes>;
  if (bands.size() != kEqNumBands || !(rate >= 8000 && rate <= 1536000))
    return Reply::fail("Reopen the EQ and listen again.");
  if (!std::isfinite(options.amount) || !std::isfinite(options.smoothingOctaves) || !std::isfinite(options.limitDb))
    return Reply::fail("Check the match settings and listen again.");
  for (const auto& band : bands)
    if (!(band.freqHz >= kEqMinFreqHz && band.freqHz <= kEqMaxFreqHz && band.q >= kEqMinQ &&
          band.q <= kEqMaxQ && std::abs(band.gainDb) <= kEqMaxAbsGainDb))
      return Reply::fail("Reset the invalid EQ band and listen again.");

  std::vector<double> hz(kBins);
  Spectrum weight{}, delta{}, residual{};
  double sum = 0, total = 0;
  for (size_t i = 0; i < kBins; ++i) {
    hz[i] = frequency(i);
    if (hz[i] < 40 || hz[i] > 16000 || !std::isfinite(target[i]) || !std::isfinite(source[i])) continue;
    // Neither a missing fundamental nor a silent high end calls for a boost.
    weight[i] = juce::jlimit(0.0, 1.0, (std::min(target[i], source[i]) + 55) / 15);
    delta[i] = target[i] - source[i];
    sum += weight[i] * delta[i];
    total += weight[i];
  }
  if (total < 6) return Reply::fail("Too little shared frequency content. Try a similar riff.");
  const double width = juce::jlimit(0.25, 1.5, options.smoothingOctaves);
  for (size_t i = 0; i < kBins; ++i) {
    double numerator = 0, denominator = 0;
    for (size_t j = 0; j < kBins; ++j) {
      const double distance = std::log2(hz[i] / hz[j]) / width;
      const double w = weight[j] * std::exp(-0.5 * distance * distance);
      numerator += w * (delta[j] - sum / total);
      denominator += w;
    }
    residual[i] = numerator / std::max(denominator, 0.001);
  }
  for (size_t i = 0; i < kBins; ++i) {
    if (options.protectBass && hz[i] <= kBassLimitHz) {
      residual[i] = 0;
      weight[i] = 8;
    }
  }

  // A 1 dB basis per editable filter captures bandwidth, overlap and the
  // actual shelf slope. Regularised coordinate descent fits just six gains.
  std::array<std::vector<double>, kEqNumBands> basis;
  for (size_t i = 0; i < bands.size(); ++i) {
    auto band = bands[i];
    if (!eq::hasGain(band.type) || (options.protectBass && band.freqHz <= 150)) continue;
    band.gainDb = 1;
    basis[i] = eq::responseDb({band}, rate, hz);
  }
  EqMatchCapture::Changes changes{};
  const double limit = juce::jlimit(0.0, EqMatchCapture::maxChangeDb, options.limitDb);
  for (int pass = 0; pass < 8; ++pass) {
    for (size_t i = 0; i < bands.size(); ++i) {
      if (basis[i].empty()) continue;
      double numerator = 0, denominator = 0.8;
      for (size_t j = 0; j < kBins; ++j) {
        const double v = basis[i][j];
        numerator += weight[j] * v * (residual[j] + changes[i] * v);
        denominator += weight[j] * v * v;
      }
      const double gain = bands[i].gainDb;
      const double next = juce::jlimit(std::max(-limit, -kEqMaxAbsGainDb - gain),
                                      std::min(limit, kEqMaxAbsGainDb - gain), numerator / denominator);
      for (size_t j = 0; j < kBins; ++j) residual[j] -= (next - changes[i]) * basis[i][j];
      changes[i] = next;
    }
  }

  // Shelf resonance or stacked bands can exceed a per-knob limit. Bound
  // the measured change across the full graph, including each band centre.
  hz.clear();
  for (int i = 0; i <= 256; ++i) hz.push_back(eq::normToFreq(i / 256.0));
  if (options.protectBass) hz.push_back(kBassLimitHz);
  for (const auto& band : bands) hz.push_back(band.freqHz);
  const auto original = eq::responseDb(bands, rate, hz);
  double scale = juce::jlimit(0.0, 1.0, options.amount);
  for (int pass = 0; pass < 5; ++pass) {
    auto candidate = bands;
    for (size_t i = 0; i < candidate.size(); ++i) candidate[i].gainDb += changes[i] * scale;
    const auto response = eq::responseDb(candidate, rate, hz);
    double ratio = 1;
    for (size_t j = 0; j < hz.size(); ++j) {
      const auto allowance = options.protectBass && hz[j] <= kBassLimitHz ? std::min(limit, 0.5) : limit;
      const auto difference = std::abs(response[j] - original[j]);
      if (difference > allowance) ratio = std::min(ratio, allowance / difference);
    }
    if (ratio >= 1) {
      for (auto& change : changes) change *= scale;
      return Reply::ok(changes);
    }
    scale *= ratio * 0.98;
  }
  return Reply::fail("Try a lower amount or a wider EQ band.");
}

}  // namespace t3k::ui::match
