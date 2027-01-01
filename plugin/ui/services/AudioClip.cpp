#include "AudioClip.h"

#include <algorithm>
#include <cmath>

namespace t3k::ui {

namespace {
constexpr int kShutdownGraceMs = 5000;
// Zeros after the last sample, so the interpolator's look-ahead and the
// samples its latency holds back all come out.
constexpr int kResampleTail = 512;

void putAscii(juce::MemoryOutputStream& out, const char* text) { out.write(text, 4); }

// A manager per use: registering the basic formats is cheap, and a
// process-lifetime one would be torn down inside the host's unload.
std::unique_ptr<juce::AudioFormatManager> makeFormats() {
  auto manager = std::make_unique<juce::AudioFormatManager>();
  manager->registerBasicFormats();
  return manager;
}
}  // namespace

juce::String AudioClip::wavName() const {
  const auto base = name.contains(".") ? name.upToLastOccurrenceOf(".", false, false) : name;
  return (base.isNotEmpty() ? base : juce::String("clip")) + ".wav";
}

juce::MemoryBlock AudioClip::encodeWav24(const std::vector<float>& samples, int sampleRate) {
  const auto dataBytes = static_cast<juce::uint32>(samples.size() * 3);
  juce::MemoryBlock block;
  juce::MemoryOutputStream out(block, false);
  out.preallocate(44 + dataBytes);
  putAscii(out, "RIFF");
  out.writeInt(static_cast<int>(36 + dataBytes));
  putAscii(out, "WAVE");
  putAscii(out, "fmt ");
  out.writeInt(16);
  out.writeShort(1);  // PCM
  out.writeShort(1);  // mono
  out.writeInt(sampleRate);
  out.writeInt(sampleRate * 3);
  out.writeShort(3);
  out.writeShort(24);
  putAscii(out, "data");
  out.writeInt(static_cast<int>(dataBytes));
  for (const float sample : samples) {
    const int v = juce::roundToInt(juce::jlimit(-1.0f, 1.0f, sample) * 8388607.0f);
    out.writeByte(static_cast<char>(v & 0xff));
    out.writeByte(static_cast<char>((v >> 8) & 0xff));
    out.writeByte(static_cast<char>((v >> 16) & 0xff));
  }
  out.flush();
  return block;
}

std::vector<float> AudioClip::waveformPeaks(const std::vector<float>& samples, int bars) {
  std::vector<float> peaks(static_cast<size_t>(std::max(0, bars)), 0.0f);
  if (samples.empty() || peaks.empty()) return peaks;
  for (size_t i = 0; i < samples.size(); ++i) {
    const auto bar = std::min(peaks.size() - 1, i * peaks.size() / samples.size());
    peaks[bar] = std::max(peaks[bar], std::abs(samples[i]));
  }
  const float loudest = *std::max_element(peaks.begin(), peaks.end());
  if (loudest > 0)
    for (auto& peak : peaks) peak /= loudest;
  return peaks;
}

std::vector<float> AudioClip::resample(const std::vector<float>& mono, double sourceRate) {
  if (mono.empty() || sourceRate <= 0 || std::abs(sourceRate - kSampleRate) < 0.5) return mono;
  const double ratio = sourceRate / kSampleRate;  // input samples per output sample
  std::vector<float> in(mono.size() + kResampleTail, 0.0f);
  std::copy(mono.begin(), mono.end(), in.begin());
  if (ratio > 1) {
    // Going down: everything above the new Nyquist would fold back. Two
    // passes of a second-order low-pass just under it.
    for (int pass = 0; pass < 2; ++pass) {
      juce::IIRFilter lowPass;
      lowPass.setCoefficients(juce::IIRCoefficients::makeLowPass(sourceRate, 0.45 * kSampleRate));
      lowPass.processSamples(in.data(), static_cast<int>(in.size()));
    }
  }
  juce::WindowedSincInterpolator sinc;
  const auto wanted = static_cast<size_t>(std::llround(static_cast<double>(mono.size()) / ratio));
  // The interpolator delays its output by its latency: produce that much
  // more and drop it from the front.
  const auto skip = static_cast<size_t>(std::llround(sinc.getBaseLatency() / ratio));
  const auto reachable = static_cast<size_t>(std::floor(static_cast<double>(in.size() - 16) / ratio));
  const auto produce = std::min(wanted + skip, reachable);
  std::vector<float> out(produce, 0.0f);
  sinc.process(ratio, in.data(), out.data(), static_cast<int>(produce));
  if (skip >= out.size()) return {};
  out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(skip));
  return out;
}

Result<AudioClip> AudioClip::read(std::unique_ptr<juce::InputStream> source, const juce::String& name,
                                 InstrumentFocus focus) {
  using R = Result<AudioClip>;
  if (source == nullptr) return R::fail("could not open the file");
  const auto sourceBytes = source->getTotalLength();
  const auto formats = makeFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats->createReaderFor(std::move(source)));
  if (reader == nullptr) return R::fail("not audio this build can read");
  const double rate = reader->sampleRate;
  const auto channels = static_cast<int>(reader->numChannels);
  const auto length = reader->lengthInSamples;
  if (rate <= 0 || channels <= 0 || length <= 0) return R::fail("empty or unreadable audio");

  const double sourceSeconds = static_cast<double>(length) / rate;
  if (sourceSeconds < kMinSeconds) return R::fail("too short");
  if (sourceSeconds > kMaxSeconds + kLengthSlackSeconds) return R::fail("too long");

  const auto frames = static_cast<int>(std::min<juce::int64>(length, std::llround(kMaxSeconds * rate)));
  juce::AudioBuffer<float> decoded(channels, frames);
  if (!reader->read(decoded.getArrayOfWritePointers(), channels, 0, frames)) return R::fail("decode failed");

  std::vector<float> mono(static_cast<size_t>(frames), 0.0f);
  for (int c = 0; c < channels; ++c) {
    const float* channel = decoded.getReadPointer(c);
    for (int i = 0; i < frames; ++i) mono[static_cast<size_t>(i)] += channel[i] / static_cast<float>(channels);
  }
  // A decoder that hands back NaN or infinity must not reach the encoder.
  for (auto& sample : mono)
    if (!std::isfinite(sample)) sample = 0.0f;

  auto samples = resample(mono, rate);
  if (focus != InstrumentFocus::fullMix) {
    std::vector<float> side;
    if (channels == 2) {
      // Reuse the source-rate buffer. The stereo difference distinguishes
      // panned instruments from sounds common to both channels.
      const auto* left = decoded.getReadPointer(0);
      const auto* right = decoded.getReadPointer(1);
      for (int i = 0; i < frames; ++i) {
        const float difference = 0.5f * (left[i] - right[i]);
        mono[static_cast<size_t>(i)] = std::isfinite(difference) ? difference : 0.0f;
      }
      side = resample(mono, rate);
    }
    if (!applyInstrumentFocus(samples, side, focus)) return R::fail("cancelled");
  }
  AudioClip clip;
  clip.name = name;
  clip.sourceBytes = sourceBytes;
  clip.seconds = static_cast<double>(samples.size()) / kSampleRate;
  if (clip.seconds < kMinSeconds) return R::fail("too short");
  clip.wav = encodeWav24(samples);
  clip.peaks = waveformPeaks(samples);
  return R::ok(std::move(clip));
}

bool AudioClip::readsMp3() { return makeFormats()->findFormatForFileExtension("mp3") != nullptr; }

juce::String AudioClip::wildcard() { return makeFormats()->getWildcardForAllFormats(); }

juce::String AudioClip::timeLabel(double seconds) {
  const int whole = std::max(0, static_cast<int>(std::floor(seconds)));
  return juce::String(whole / 60) + ":" + juce::String(whole % 60).paddedLeft('0', 2);
}

juce::String AudioClip::sizeLabel(juce::int64 bytes) {
  return juce::String(static_cast<double>(bytes) / (1024.0 * 1024.0), 2) + " MB";
}

// Loader
class AudioClipLoader::Job : public juce::ThreadPoolJob {
public:
  Job(juce::WeakReference<AudioClipLoader> owner, int run, juce::URL file,
      std::function<void(Result<AudioClip>)> reply, InstrumentFocus focus)
      : ThreadPoolJob("audio clip"), owner_(std::move(owner)), run_(run), file_(std::move(file)),
        reply_(std::move(reply)), focus_(focus) {}

  JobStatus runJob() override {
    auto name = file_.getLocalFile().getFileName();
    if (name.isEmpty()) name = juce::URL::removeEscapeChars(file_.getFileName());
#if JUCE_IOS
    // The picked document lives outside the sandbox: the URL's own stream
    // opens it through the security scope JUCE bookmarked.
    auto source = file_.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress));
#else
    std::unique_ptr<juce::InputStream> source = file_.getLocalFile().createInputStream();
#endif
    auto clip = AudioClip::read(std::move(source), name, focus_);
    if (shouldExit()) return jobHasFinished;
    juce::MessageManager::callAsync(
        [owner = owner_, run = run_, reply = std::move(reply_), clip = std::move(clip)]() mutable {
          if (owner != nullptr && owner->run_ == run) reply(std::move(clip));
        });
    return jobHasFinished;
  }

private:
  juce::WeakReference<AudioClipLoader> owner_;
  int run_;
  juce::URL file_;
  std::function<void(Result<AudioClip>)> reply_;
  InstrumentFocus focus_;
};

AudioClipLoader::AudioClipLoader() = default;

AudioClipLoader::~AudioClipLoader() {
  masterReference.clear();
  pool_.removeAllJobs(true, kShutdownGraceMs);
}

void AudioClipLoader::load(const juce::URL& file, std::function<void(Result<AudioClip>)> reply,
                           InstrumentFocus focus) {
  cancel();
  pool_.addJob(new Job(juce::WeakReference<AudioClipLoader>(this), run_, file, std::move(reply), focus), true);
}

void AudioClipLoader::cancel() {
  ++run_;
  pool_.removeAllJobs(true, 0);
}

}  // namespace t3k::ui
