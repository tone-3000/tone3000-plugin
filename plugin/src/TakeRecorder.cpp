#include "TakeRecorder.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>

namespace {
constexpr int kQueueFrames = 262144;
constexpr int kChunkFrames = 4096;
constexpr int kLiveColumns = 250;
constexpr float kTrimThreshold = 0.003162278f;  // -50 dBFS
enum class Transport { idle, recording, seeking, playing };
enum class IoError { none, write, overflow, read, underrun, channels };

juce::String describe(IoError error) {
  switch (error) {
    case IoError::write:
      return "Could not write the recording. Check free disk space.";
    case IoError::overflow:
      return "Recording stopped: the disk could not keep up.";
    case IoError::read:
      return "Could not read the recording.";
    case IoError::underrun:
      return "Playback stopped: the disk could not keep up.";
    case IoError::channels:
      return "Recording stopped: the audio device changed.";
    case IoError::none:
      return {};
  }
  return {};
}

void report(std::atomic<IoError>& error, IoError value) {
  auto empty = IoError::none;
  error.compare_exchange_strong(empty, value, std::memory_order_relaxed);
}

class CheckedOutput final : public juce::OutputStream {
public:
  CheckedOutput(std::unique_ptr<juce::FileOutputStream> file, std::atomic<IoError>& error)
      : file_(std::move(file)), error_(error) {}
  ~CheckedOutput() override { flush(); }
  juce::int64 getPosition() override { return file_->getPosition(); }
  bool setPosition(juce::int64 position) override {
    const bool ok = file_->setPosition(position);
    if (!ok)
      report(error_, IoError::write);
    return ok;
  }
  bool write(const void* data, size_t bytes) override {
    const bool ok = file_->write(data, bytes);
    if (!ok)
      report(error_, IoError::write);
    return ok;
  }
  void flush() override {
    file_->flush();
    if (file_->getStatus().failed())
      report(error_, IoError::write);
  }

private:
  std::unique_ptr<juce::FileOutputStream> file_;
  std::atomic<IoError>& error_;
};

class CheckedReader final : public juce::AudioFormatReader {
public:
  CheckedReader(std::unique_ptr<juce::AudioFormatReader> source, std::atomic<IoError>& error)
      : AudioFormatReader(nullptr, source->getFormatName()),
        source_(std::move(source)),
        error_(error) {
    sampleRate = source_->sampleRate;
    lengthInSamples = source_->lengthInSamples;
    numChannels = source_->numChannels;
    bitsPerSample = source_->bitsPerSample;
    usesFloatingPointData = source_->usesFloatingPointData;
  }
  bool readSamples(int* const* channels,
                   int count,
                   int offset,
                   juce::int64 start,
                   int samples) override {
    const bool ok = source_->readSamples(channels, count, offset, start, samples);
    if (!ok)
      report(error_, IoError::read);
    return ok;
  }

private:
  std::unique_ptr<juce::AudioFormatReader> source_;
  std::atomic<IoError>& error_;
};

class AudioGate {
public:
  explicit AudioGate(std::atomic_flag& flag) : flag_(flag) {
    while (flag_.test_and_set(std::memory_order_acquire))
      juce::Thread::yield();
  }
  ~AudioGate() { flag_.clear(std::memory_order_release); }

private:
  std::atomic_flag& flag_;
};
}  // namespace

struct TakeRecorder::Impl : juce::Thread {
  Impl() : Thread("Take recorder") {}
  ~Impl() { stopLocked(); }

  std::unique_ptr<juce::AudioFormatReader> reader() const {
    if (!file_)
      return {};
    juce::WavAudioFormat format;
    return std::unique_ptr<juce::AudioFormatReader>(
        format.createReaderFor(file_->getFile().createInputStream().release(), true));
  }

  void stopLocked(Transport next = Transport::idle) {
    transport_.store(next, std::memory_order_relaxed);
    stopThread(-1);
    if (resampler_)
      resampler_->releaseResources();
    resampler_.reset();
    source_.reset();
    if (writer_) {
      writer_.reset();
      if (auto take = reader()) {
        frames_.store(take->lengthInSamples, std::memory_order_relaxed);
        takeRate_ = take->sampleRate;
      } else {
        frames_.store(0, std::memory_order_relaxed);
        report(ioError_, IoError::write);
      }
    }
    position_.store(0, std::memory_order_relaxed);
    fifo_.reset();
  }

  juce::Result startPlayback(double seconds) {
    stopLocked(Transport::seeking);
    const auto fail = [this](const char* message) {
      transport_.store(Transport::idle, std::memory_order_relaxed);
      return juce::Result::fail(message);
    };
    if (frames_.load(std::memory_order_relaxed) == 0)
      return fail("Record a take first.");
    if (deviceRate_ <= 0 || channels_ == 0)
      return fail("Choose an audio output before playback.");
    auto take = reader();
    if (!take)
      return fail("Could not open the recording.");
    playChannels_ = static_cast<int>(take->numChannels);
    playFrames_ = static_cast<juce::int64>(
        std::llround(take->lengthInSamples * deviceRate_ / take->sampleRate));
    ioError_.store(IoError::none, std::memory_order_relaxed);
    source_ = std::make_unique<juce::AudioFormatReaderSource>(
        new CheckedReader(std::move(take), ioError_), true);
    resampler_ = std::make_unique<juce::ResamplingAudioSource>(source_.get(), false, playChannels_);
    resampler_->setResamplingRatio(takeRate_ / deviceRate_);
    resampler_->prepareToPlay(kChunkFrames, deviceRate_);
    const double start =
        juce::jlimit(0.0, frames_.load(std::memory_order_relaxed) / takeRate_, seconds);
    source_->setNextReadPosition(std::llround(start * takeRate_));
    produced_ = juce::jlimit<juce::int64>(0, playFrames_, std::llround(start * deviceRate_));
    position_.store(produced_, std::memory_order_relaxed);
    while (fill()) {
    }
    if (ioError_.load(std::memory_order_relaxed) != IoError::none ||
        (produced_ < playFrames_ && !startThread()))
      return fail("Could not start playback.");
    transport_.store(Transport::playing, std::memory_order_relaxed);
    return juce::Result::ok();
  }

  bool drain() {
    const int count = std::min(kChunkFrames, fifo_.getNumReady());
    if (count == 0)
      return false;
    const auto read = fifo_.read(count);
    consume(read.startIndex1, read.blockSize1);
    if (read.blockSize2 > 0)
      consume(read.startIndex2, read.blockSize2);
    return true;
  }

  void write(const juce::AudioBuffer<float>& buffer, int start, int count) {
    if (count == 0)
      return;
    if (!writer_->writeFromAudioSampleBuffer(buffer, start, count))
      report(ioError_, IoError::write);
    unflushed_ += count;
    if (unflushed_ >= writer_->getSampleRate()) {
      if (!writer_->flush())
        report(ioError_, IoError::write);
      unflushed_ = 0;
    }
  }

  void consume(int start, int count) {
    updateWaveform(start, count);
    if (trimPending_) {
      int quiet = 0;
      for (; quiet < count; ++quiet) {
        float peak = 0;
        for (int ch = 0; ch < channels_; ++ch)
          peak = std::max(peak, std::abs(ring_.getSample(ch, start + quiet)));
        if (peak >= kTrimThreshold)
          break;
        for (int ch = 0; ch < channels_; ++ch)
          preRoll_.setSample(ch, preRollNext_, ring_.getSample(ch, start + quiet));
        preRollNext_ = (preRollNext_ + 1) % preRoll_.getNumSamples();
        preRollCount_ = std::min(preRollCount_ + 1, preRoll_.getNumSamples());
      }
      if (quiet == count)
        return;
      const int tail = std::min(preRollNext_, preRollCount_);
      write(preRoll_, preRoll_.getNumSamples() - (preRollCount_ - tail), preRollCount_ - tail);
      write(preRoll_, preRollNext_ - tail, tail);
      trimPending_ = false;
      start += quiet;
      count -= quiet;
    }
    write(ring_, start, count);
  }

  void updateWaveform(int start, int count) {
    const std::lock_guard<std::mutex> lock(waveformMutex_);
    const int framesPerColumn = std::max(1, juce::roundToInt(deviceRate_ * 0.04));
    while (count > 0) {
      const int size = std::min(count, framesPerColumn - columnFrames_);
      for (int ch = 0; ch < channels_; ++ch)
        live_[liveNext_] = live_[liveNext_].getUnionWith(ring_.findMinMax(ch, start, size));
      columnFrames_ += size;
      start += size;
      count -= size;
      if (columnFrames_ == framesPerColumn) {
        liveNext_ = (liveNext_ + 1) % kLiveColumns;
        liveCount_ = std::min(liveCount_ + 1, kLiveColumns - 1);
        live_[liveNext_] = {};
        columnFrames_ = 0;
      }
    }
  }

  juce::Array<juce::var> liveWaveform() const {
    const std::lock_guard<std::mutex> lock(waveformMutex_);
    juce::Array<juce::var> result;
    result.ensureStorageAllocated((liveCount_ + 1) * 2);
    for (int i = liveCount_; i >= 0; --i) {
      const auto range = live_[(liveNext_ - i + kLiveColumns) % kLiveColumns];
      result.add(range.getStart(), range.getEnd());
    }
    return result;
  }

  bool fill() {
    const int count =
        static_cast<int>(std::min<juce::int64>(kChunkFrames, playFrames_ - produced_));
    if (count == 0 || fifo_.getFreeSpace() < count)
      return false;
    resampler_->getNextAudioBlock({&scratch_, 0, count});
    if (ioError_.load(std::memory_order_relaxed) != IoError::none)
      return false;
    const auto write = fifo_.write(count);
    for (int channel = 0; channel < playChannels_; ++channel) {
      ring_.copyFrom(channel, write.startIndex1, scratch_, channel, 0, write.blockSize1);
      ring_.copyFrom(channel, write.startIndex2, scratch_, channel, write.blockSize1,
                     write.blockSize2);
    }
    produced_ += count;
    return true;
  }

  void run() override {
    const bool recording = writer_ != nullptr;
    while (!threadShouldExit() && ioError_.load(std::memory_order_relaxed) == IoError::none) {
      if (!recording && produced_ >= playFrames_)
        break;
      if (!(recording ? drain() : fill()))
        wait(2);
    }
    if (recording) {
      while (drain()) {
      }
      if (!writer_->flush())
        report(ioError_, IoError::write);
    }
  }

  mutable std::mutex control_;
  std::atomic_flag gate_ = ATOMIC_FLAG_INIT;
  std::atomic<Transport> transport_{Transport::idle};
  std::atomic<IoError> ioError_{IoError::none};
  std::atomic<juce::int64> frames_{0}, position_{0};
  juce::AbstractFifo fifo_{kQueueFrames};
  juce::AudioBuffer<float> ring_, scratch_, preRoll_;
  bool trimPending_ = false;
  int preRollNext_ = 0, preRollCount_ = 0;
  mutable std::mutex waveformMutex_;
  std::array<juce::Range<float>, kLiveColumns> live_{};
  int liveNext_ = 0, liveCount_ = 0, columnFrames_ = 0;
  double deviceRate_ = 0, takeRate_ = 0;
  int channels_ = 0, playChannels_ = 0;
  juce::int64 playFrames_ = 0, produced_ = 0, unflushed_ = 0;
  std::unique_ptr<juce::TemporaryFile> file_;
  std::unique_ptr<juce::AudioFormatWriter> writer_;
  std::unique_ptr<juce::AudioFormatReaderSource> source_;
  std::unique_ptr<juce::ResamplingAudioSource> resampler_;
};

TakeRecorder::TakeRecorder() : impl_(std::make_unique<Impl>()) {}
TakeRecorder::~TakeRecorder() = default;

void TakeRecorder::prepare(double sampleRate, int outputChannels) {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  impl_->stopLocked();
  impl_->deviceRate_ = std::isfinite(sampleRate) && sampleRate > 0 ? sampleRate : 0;
  impl_->channels_ = std::clamp(outputChannels, 0, 2);
  if (impl_->deviceRate_ > 0 && impl_->channels_ > 0) {
    impl_->ring_.setSize(2, kQueueFrames, false, false, true);
    impl_->scratch_.setSize(2, kChunkFrames, false, false, true);
  }
}

void TakeRecorder::release() {
  prepare(0, 0);
}

juce::Result TakeRecorder::record(bool trimStart) {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  impl_->stopLocked();
  if (impl_->deviceRate_ <= 0 || impl_->channels_ == 0)
    return juce::Result::fail("Choose an audio output before recording.");
  auto candidate = std::make_unique<juce::TemporaryFile>(".wav");
  auto output = candidate->getFile().createOutputStream();
  if (!output || output->getStatus().failed())
    return juce::Result::fail("Could not create a recording file. Check free disk space.");
  impl_->ioError_.store(IoError::none, std::memory_order_relaxed);
  std::unique_ptr<juce::OutputStream> stream =
      std::make_unique<CheckedOutput>(std::move(output), impl_->ioError_);
  juce::WavAudioFormat format;
  impl_->writer_ = format.createWriterFor(
      stream, juce::AudioFormatWriterOptions()
                  .withSampleRate(impl_->deviceRate_)
                  .withNumChannels(impl_->channels_)
                  .withBitsPerSample(32)
                  .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
  if (!impl_->writer_ || impl_->ioError_.load(std::memory_order_relaxed) != IoError::none) {
    impl_->writer_.reset();
    return juce::Result::fail("Could not open the recording WAV.");
  }
  impl_->unflushed_ = 0;
  impl_->trimPending_ = trimStart;
  if (trimStart)
    impl_->preRoll_.setSize(impl_->channels_, std::max(1, juce::roundToInt(impl_->deviceRate_)));
  impl_->preRollNext_ = impl_->preRollCount_ = 0;
  impl_->liveNext_ = impl_->liveCount_ = impl_->columnFrames_ = 0;
  impl_->live_[0] = {};
  if (!impl_->startThread()) {
    impl_->writer_.reset();
    return juce::Result::fail("Could not start recording.");
  }
  impl_->file_ = std::move(candidate);
  impl_->takeRate_ = impl_->deviceRate_;
  impl_->frames_.store(0, std::memory_order_relaxed);
  impl_->transport_.store(Transport::recording, std::memory_order_relaxed);
  return juce::Result::ok();
}

void TakeRecorder::stop() {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  const auto position = impl_->position_.load(std::memory_order_relaxed);
  impl_->stopLocked();
  impl_->position_.store(position, std::memory_order_relaxed);
}

juce::Result TakeRecorder::play() {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  const double position =
      impl_->deviceRate_ > 0 ? impl_->position_.load(std::memory_order_relaxed) / impl_->deviceRate_
                             : 0;
  const double duration =
      impl_->takeRate_ > 0 ? impl_->frames_.load(std::memory_order_relaxed) / impl_->takeRate_ : 0;
  return impl_->startPlayback(position < duration ? position : 0);
}

juce::Result TakeRecorder::seek(double seconds) {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  if (impl_->writer_)
    return juce::Result::fail("Stop recording before seeking.");
  if (!std::isfinite(seconds) || impl_->takeRate_ <= 0 || impl_->deviceRate_ <= 0)
    return juce::Result::fail("Choose an audio output and record a take first.");
  const auto frames = impl_->frames_.load(std::memory_order_relaxed);
  const auto position = juce::jlimit(0.0, frames / impl_->takeRate_, seconds);
  if (impl_->transport_.load(std::memory_order_relaxed) == Transport::playing)
    return impl_->startPlayback(position);
  impl_->position_.store(std::llround(position * impl_->deviceRate_), std::memory_order_relaxed);
  return juce::Result::ok();
}

juce::Result TakeRecorder::save(const juce::File& destination) {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const AudioGate gate(impl_->gate_);
  const auto position = impl_->position_.load(std::memory_order_relaxed);
  impl_->stopLocked();
  impl_->position_.store(position, std::memory_order_relaxed);
  if (impl_->frames_.load(std::memory_order_relaxed) == 0)
    return juce::Result::fail("Record a take first.");
  if (destination == juce::File() || destination.isDirectory())
    return juce::Result::fail("Choose a WAV filename.");
  juce::TemporaryFile replacement(destination);
  {
    auto input = impl_->file_->getFile().createInputStream();
    auto output = replacement.getFile().createOutputStream();
    if (!input || !output || output->getStatus().failed())
      return juce::Result::fail("Could not open the destination.");
    const auto bytes = input->getTotalLength();
    const auto copied = output->writeFromInputStream(*input, -1);
    output->flush();
    if (copied != bytes || output->getStatus().failed())
      return juce::Result::fail("Could not save the WAV. Check free disk space.");
  }
  if (!replacement.overwriteTargetFileWithTemporary())
    return juce::Result::fail("Could not replace the destination WAV.");
  return juce::Result::ok();
}

juce::var TakeRecorder::state() const {
  const std::lock_guard<std::mutex> lock(impl_->control_);
  const auto error = impl_->ioError_.load(std::memory_order_relaxed);
  const auto transport =
      error == IoError::none ? impl_->transport_.load(std::memory_order_relaxed) : Transport::idle;
  const auto frames = impl_->frames_.load(std::memory_order_relaxed);
  auto result = std::make_unique<juce::DynamicObject>();
  result->setProperty("file", impl_->file_ && !impl_->writer_
                                  ? impl_->file_->getFile().getFullPathName()
                                  : juce::String());
  result->setProperty("available", true);
  result->setProperty("recording", transport == Transport::recording);
  result->setProperty("playing", transport == Transport::playing);
  if (transport == Transport::recording)
    result->setProperty("liveWaveform", impl_->liveWaveform());
  result->setProperty("trimmedEmpty",
                      impl_->file_ && !impl_->writer_ && impl_->trimPending_ && frames == 0);
  result->setProperty("hasTake", frames > 0);
  result->setProperty("duration", impl_->takeRate_ > 0 ? frames / impl_->takeRate_ : 0.0);
  result->setProperty("position",
                      impl_->deviceRate_ > 0
                          ? impl_->position_.load(std::memory_order_relaxed) / impl_->deviceRate_
                          : 0.0);
  result->setProperty("error", describe(error));
  return juce::var(result.release());
}

bool TakeRecorder::process(juce::AudioBuffer<float>& output) {
  // UI/device operations may wait for disk I/O; the audio callback must not.
  if (impl_->gate_.test_and_set(std::memory_order_acquire)) {
    const auto transport = impl_->transport_.load(std::memory_order_relaxed);
    if (transport == Transport::playing || transport == Transport::seeking) {
      output.clear();
      return true;
    }
    return false;
  }
  struct Unlock {
    std::atomic_flag& flag;
    ~Unlock() { flag.clear(std::memory_order_release); }
  } unlock{impl_->gate_};
  const int count = output.getNumSamples();
  const auto transport = impl_->transport_.load(std::memory_order_relaxed);
  if (count == 0 || transport == Transport::idle)
    return false;
  if (impl_->ioError_.load(std::memory_order_relaxed) != IoError::none) {
    impl_->transport_.store(Transport::idle, std::memory_order_relaxed);
    if (transport == Transport::playing)
      output.clear();
    return transport == Transport::playing;
  }
  if (transport == Transport::recording) {
    if (output.getNumChannels() < impl_->channels_ || impl_->fifo_.getFreeSpace() < count) {
      report(impl_->ioError_,
             output.getNumChannels() < impl_->channels_ ? IoError::channels : IoError::overflow);
      impl_->transport_.store(Transport::idle, std::memory_order_relaxed);
      return false;
    }
    const auto write = impl_->fifo_.write(count);
    for (int channel = 0; channel < impl_->channels_; ++channel) {
      impl_->ring_.copyFrom(channel, write.startIndex1, output, channel, 0, write.blockSize1);
      impl_->ring_.copyFrom(channel, write.startIndex2, output, channel, write.blockSize1,
                            write.blockSize2);
    }
    impl_->frames_.fetch_add(count, std::memory_order_relaxed);
    return false;
  }
  const auto position = impl_->position_.load(std::memory_order_relaxed);
  const int toRead = static_cast<int>(std::min<juce::int64>(count, impl_->playFrames_ - position));
  output.clear();
  if (impl_->fifo_.getNumReady() < toRead) {
    report(impl_->ioError_, IoError::underrun);
    impl_->transport_.store(Transport::idle, std::memory_order_relaxed);
    return true;
  }
  const auto read = impl_->fifo_.read(toRead);
  for (int channel = 0; channel < std::min(2, output.getNumChannels()); ++channel) {
    const int source = std::min(channel, impl_->playChannels_ - 1);
    output.copyFrom(channel, 0, impl_->ring_, source, read.startIndex1, read.blockSize1);
    output.copyFrom(channel, read.blockSize1, impl_->ring_, source, read.startIndex2,
                    read.blockSize2);
  }
  if (output.getNumChannels() == 1 && impl_->playChannels_ == 2) {
    output.applyGain(0.5f);
    output.addFrom(0, 0, impl_->ring_, 1, read.startIndex1, read.blockSize1, 0.5f);
    output.addFrom(0, read.blockSize1, impl_->ring_, 1, read.startIndex2, read.blockSize2, 0.5f);
  }
  impl_->position_.store(position + toRead, std::memory_order_relaxed);
  if (position + toRead >= impl_->playFrames_)
    impl_->transport_.store(Transport::idle, std::memory_order_relaxed);
  return true;
}
