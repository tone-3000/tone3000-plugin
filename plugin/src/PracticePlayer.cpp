#include "PracticePlayer.h"

#include "PracticeRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>

namespace t3k {

namespace {
constexpr int kMaxFrames = 24000000;  // 192 MB, decoded stereo
constexpr int kPackets = 17;          // 320 ms of look-ahead
constexpr int kPauseFade = 64;
constexpr int kRecordFrames = 262144;
constexpr int kMaxTakeFrames = 300000000;  // 1.8 GB at 24-bit stereo
constexpr int kDeviceMin = 8000;
constexpr auto kCheckDevice = "Check your audio device.";
constexpr auto kPerformanceSaved = "Performance saved.";

float safeSample(float sample) {
  return std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f;
}

bool validRate(double rate) { return rate >= kDeviceMin && rate <= practice::kMaxRate; }

std::filesystem::path nativePath(const juce::File& file) {
#if JUCE_WINDOWS
  return file.getFullPathName().toWideCharPointer();
#else
  return file.getFullPathName().toRawUTF8();
#endif
}

// The staging file is also the recovery copy if writing or publishing fails.
// Reserve its name exclusively before giving the empty file to the WAV writer.
bool reserveTake(const juce::File& file) {
  const auto path = nativePath(file);
#if JUCE_WINDOWS
  std::FILE* stream = nullptr;
  if (_wfopen_s(&stream, path.c_str(), L"wbx") != 0) return false;
#else
  auto* stream = std::fopen(path.c_str(), "wbx");
#endif
  if (!stream) return false;
  std::fclose(stream);
  return true;
}

// The WAV writer's flush only rewrites the header and seeks. Its destructor
// writes the header again. Check the underlying file after that final write.
struct TakeStream final : juce::FileOutputStream {
  TakeStream(const juce::File& file, bool& failed) : FileOutputStream(file), writeFailed(failed) {}
  ~TakeStream() override {
    flush();
    if (getStatus().failed()) writeFailed = true;
  }
  bool& writeFailed;
};

juce::AudioFormatWriterOptions takeOptions(int rate) {
  return juce::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(2).withBitsPerSample(24);
}

// A failed FileOutputStream can reject even the WAV writer's final header.
// Rebuild the same header on a fresh stream using only complete frames on disk.
void repairTakeHeader(const juce::File& file, int rate) {
  juce::MemoryBlock header;
  std::unique_ptr<juce::OutputStream> buffer = std::make_unique<juce::MemoryOutputStream>(header, false);
  if (!juce::WavAudioFormat().createWriterFor(buffer, takeOptions(rate))) return;
  const int headerSize = static_cast<int>(header.getSize());
  constexpr int frameSize = 6;  // 24-bit stereo
  const auto available = file.getSize() - headerSize;
  if (available < frameSize || available > kMaxTakeFrames * frameSize) return;
  const int bytes = static_cast<int>(available / frameSize) * frameSize;
  // JUCE pads the RIFF header, with the data chunk header last.
  juce::MemoryOutputStream updated(header, true);
  updated.setPosition(4);
  updated.writeInt(headerSize - 8 + bytes);
  updated.setPosition(headerSize - 4);
  updated.writeInt(bytes);
  juce::FileOutputStream out(file);
  if (out.openedOk() && out.setPosition(0)) out.write(updated.getData(), updated.getDataSize());
}
}  // namespace

struct PracticePlayer::Worker : juce::Thread {
  Worker() : Thread("Practice audio") {}
  ~Worker() override { stopThread(-1); }

  // Only UI, device setup and worker touch the control lock. Packets and
  // cursor updates carry a revision so seeking never waits for a render
  // and a late callback cannot move the playhead on a new track.
  std::mutex control;
  State view;
  bool enabled = false;
  int rate = 0, takeRate = 0;
  juce::File pending, destination;
  unsigned fileRevision = 0;
  std::atomic<unsigned> generation{1}, playing{0}, ready{0};
  std::atomic<juce::uint64> progress{0};
  std::atomic<float> level{0.5f};

  juce::AbstractFifo playback{kPackets};
  practice::Packet packets[kPackets];
  int offset = 0;  // audio-thread cursor within the front packet
  int faded = 0;
  float gain = 0, previous[2]{};

  // The recorder is a second SPSC queue in the opposite direction. Its
  // storage stays put across takes, device changes and editor destruction.
  juce::AbstractFifo captureQueue{kRecordFrames};
  juce::AudioBuffer<float> captured{2, kRecordFrames};
  std::atomic<Take> take{Take::idle};
  std::atomic<bool> capturing{false}, shortened{false};
  std::atomic<int> frames{0};

  // Worker only.
  juce::AudioBuffer<float> source;
  double sourceRate = 0;
  practice::Renderer renderer;
  juce::File staged;
  bool writeFailed = false;
  std::unique_ptr<juce::AudioFormatWriter> writer;
#if defined(T3K_TEST_FILES_DIR)
  OpenStream openStream;
#endif

  State snapshot() const {
    State s = view;
    const auto cursor = progress.load();
    if (static_cast<unsigned>(cursor >> 32) == generation.load()) {
      s.position = std::min(s.duration, (cursor & 0x00ffffff) / 1000.0);
      s.settings.speed = static_cast<int>((cursor >> 24) & 255);
    }
    s.playing = playing.load() != 0;
    s.ready = ready.load() == generation.load();
    s.take = take.load();
    if (takeRate > 0) s.recorded = static_cast<double>(frames.load()) / takeRate;
    return s;
  }

  void reposition(double seconds, bool resume) {
    const auto& s = view.settings;
    view.position = std::clamp(seconds, 0.0, view.duration);
    if (s.loop && (view.position < s.a || view.position >= s.b)) view.position = s.a;
    ++generation;
    playing.store(resume && enabled && rate > 0 && view.position < view.duration ? generation.load() : 0);
    notify();
  }

  void decode(const juce::File& file, unsigned revision) {
    source.setSize(0, 0);
    if (file == juce::File()) return;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    State loaded;
    if (!reader || !validRate(reader->sampleRate) || reader->numChannels < 1 ||
        reader->numChannels > 2 || reader->lengthInSamples < 0.25 * reader->sampleRate) {
      loaded.message = "Choose a mono or stereo track, at least 0.25 s.";
    } else if (reader->lengthInSamples > kMaxFrames) {
      loaded.message = "Track too long (max 24 million frames).";
    } else {
      const auto count = static_cast<int>(reader->lengthInSamples);
      sourceRate = reader->sampleRate;
      source.setSize(2, count);
      for (int i = 0; i < count; i += 32768) {
        {
          std::lock_guard lock(control);
          if (revision != fileRevision || threadShouldExit()) return;
        }
        const int n = std::min(count - i, 32768);
        if (!reader->read(&source, i, n, i, true, true)) {
          loaded.message = "Could not decode this track.";
          break;
        }
        for (int c = 0; c < 2; ++c) {
          auto* samples = source.getWritePointer(c);
          for (int j = i; j < i + n; ++j) {
            samples[j] = safeSample(samples[j]);
            auto& bar = loaded.peaks[static_cast<size_t>(j) * loaded.peaks.size() / static_cast<size_t>(count)];
            bar = std::max(bar, std::abs(samples[j]));
          }
        }
      }
      if (loaded.message.isEmpty()) {
        loaded.duration = loaded.settings.b = count / sourceRate;
        loaded.name = file.getFileName();
      }
    }
    std::lock_guard lock(control);
    if (revision != fileRevision) return;
    loaded.settings.volume = view.settings.volume;
    view = loaded;
    reposition(0, false);
  }

  void openTake() {
    // All file operations, including finalisation and error reporting, are
    // off the callback. Publish a new file only after closing the WAV header.
    const auto candidate = destination.getSiblingFile("T3K-" + juce::Uuid().toString().substring(0, 12) + ".wav");
    if (candidate != destination && !destination.exists() && reserveTake(candidate)) {
      staged = candidate;
      writeFailed = false;
      std::unique_ptr<juce::FileOutputStream> stream;
#if defined(T3K_TEST_FILES_DIR)
      if (openStream) stream = openStream(staged, writeFailed);
#endif
      if (!stream) stream = std::make_unique<TakeStream>(staged, writeFailed);
      if (stream->openedOk()) {
        std::unique_ptr<juce::OutputStream> out = std::move(stream);
        writer = juce::WavAudioFormat().createWriterFor(out, takeOptions(takeRate));
      }
    }
    if (!writer) {
      if (staged != juce::File()) staged.deleteFile();
      staged = juce::File();
      std::lock_guard lock(control);
      view.message = "Choose a new, writable WAV file.";
      take.store(Take::idle);
      return;
    }
    auto expected = Take::opening;
    take.compare_exchange_strong(expected, Take::recording);
  }

  void drainTake() {
    const bool closing = take.load() == Take::saving && !capturing.load();
    const int count = captureQueue.getNumReady();
    if (count > 0) {
      const auto block = captureQueue.read(count);
      const auto write = [&](int start, int n) {
        if (n > 0 && !writeFailed && !writer->writeFromAudioSampleBuffer(captured, start, n)) {
          writeFailed = true;
          take.store(Take::saving);
        }
      };
      write(block.startIndex1, block.blockSize1);
      write(block.startIndex2, block.blockSize2);
    }
    if (!closing) return;
    const bool flushed = writer && !writeFailed && frames.load() > 0 && writer->flush();
    writer.reset();
    // Link creation is one atomic no-replace operation. An existing file or
    // a filesystem without hard links leaves the complete WAV under its
    // original name in the selected directory. Never unlink the destination.
    juce::File recovery;
    juce::String message;
    if (flushed && !writeFailed) {
      std::error_code error;
      std::filesystem::create_hard_link(nativePath(staged), nativePath(destination), error);
      if (error) {
        recovery = staged;
        message = (shortened.load() ? "Partial " : "Saved as ") + staged.getFileName();
      } else {
        message = shortened.load() ? "Partial take saved (recording limit)." : kPerformanceSaved;
      }
    } else if (frames.load() > 0 && staged != juce::File()) {
      repairTakeHeader(staged, takeRate);
      recovery = staged;
      message = "Unverified " + staged.getFileName();
    } else {
      message = "No audio recorded.";
    }
    if (recovery == juce::File() && staged != juce::File()) staged.deleteFile();
    staged = juce::File();
    std::lock_guard lock(control);
    view.recoveredTake = recovery;
    view.message = message;
    take.store(Take::idle);
  }

  void run() override {
    unsigned loaded = 0, rendering = 0;
    bool ended = true;
    while (!threadShouldExit() || take.load() != Take::idle) {
      if (take.load() == Take::opening) openTake();
      if (take.load() != Take::idle) drainTake();
      juce::File file;
      bool changed = false;
      {
        std::lock_guard lock(control);
        if (fileRevision != loaded) {
          file = pending;
          loaded = fileRevision;
          changed = true;
          ended = true;
        } else if (generation.load() != rendering) {
          rendering = generation.load();
          ended = !enabled || !rate || view.duration <= 0;
          if (!ended) renderer.reset(source, sourceRate, rate, view.settings, view.position);
        }
      }
      if (changed) {
        decode(file, loaded);
        continue;
      }
      if (!ended && playback.getFreeSpace() > 0) {
        int first, n, second, n2;
        playback.prepareToWrite(1, first, n, second, n2);
        auto& packet = packets[first];
        if (renderer.render(packet)) {
          packet.generation = rendering;
          playback.finishedWrite(1);
          ready.store(rendering);
          ended = packet.last;
          continue;
        }
        ended = true;
      }
      if (threadShouldExit() && take.load() == Take::idle) break;
      wait(playing.load() != 0 || take.load() != Take::idle || (!ended && ready.load() != rendering) ? 4 : -1);
    }
  }
};

PracticePlayer::PracticePlayer() : worker(std::make_unique<Worker>()) {}
#if defined(T3K_TEST_FILES_DIR)
PracticePlayer::PracticePlayer(OpenStream openStreamForTesting) : PracticePlayer() {
  worker->openStream = std::move(openStreamForTesting);
}
#endif
PracticePlayer::~PracticePlayer() { setEnabled(false); }

void PracticePlayer::prepare(double outputRate) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  const int newRate = validRate(outputRate) ? juce::roundToInt(outputRate) : 0;
  if (newRate == w.rate) return;
  stopRecording();
  const auto current = w.snapshot();
  w.rate = newRate;
  if (newRate && w.view.message == kCheckDevice) w.view.message.clear();
  w.view.settings.speed = current.settings.speed;
  w.reposition(current.position, false);
}

void PracticePlayer::setEnabled(bool enable) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (enable == w.enabled) return;
  if (enable && !w.isThreadRunning() && !w.startThread()) {
    w.view.message = "Unable to start practice audio.";
    return;
  }
  w.enabled = enable;
  if (!enable) {
    stopRecording();
    w.pending = juce::File();
    ++w.fileRevision;
    w.view = {};
    w.level.store(0.5f);
    w.reposition(0, false);
  }
}

PracticePlayer::State PracticePlayer::state() const {
  std::lock_guard lock(worker->control);
  return worker->snapshot();
}

void PracticePlayer::load(const juce::File& file) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (!w.enabled || file == juce::File() || w.take.load() != Take::idle) return;
  w.pending = file;
  ++w.fileRevision;
  const auto volume = w.view.settings.volume;
  w.view = {};
  w.view.settings.volume = volume;
  w.view.loading = true;
  w.reposition(0, false);
}

void PracticePlayer::configure(Settings options) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (!w.enabled || w.view.duration <= 0 || !std::isfinite(options.a) || !std::isfinite(options.b)) return;
  const auto current = w.snapshot();
  options.speed = std::clamp(options.speed, 50, 100);
  options.volume = std::clamp(options.volume, 0, 100);
  options.semitones = std::clamp(options.semitones, -12, 12);
  options.a = std::clamp(options.a, 0.0, current.duration - 0.25);
  options.b = std::clamp(options.b, std::min(options.a + 0.25, current.duration), current.duration);
  if (!options.loop) options.trainer = false;
  w.view.settings = options;
  w.level.store(options.volume / 100.0f);
  const auto& old = current.settings;
  if (options.speed != old.speed || options.semitones != old.semitones || options.loop != old.loop ||
      options.trainer != old.trainer || options.reduction != old.reduction ||
      (options.loop && (options.a != old.a || options.b != old.b)))
    w.reposition(current.position, current.playing);
}

void PracticePlayer::seek(double seconds) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (!std::isfinite(seconds) || w.view.duration <= 0) return;
  const auto current = w.snapshot();
  w.view.settings.speed = current.settings.speed;
  w.reposition(seconds, current.playing);
}

void PracticePlayer::play(bool playNow) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (!w.enabled || w.view.duration <= 0) return;
  if (playNow && !w.rate) {
    w.view.message = kCheckDevice;
    return;
  }
  // Keep warnings and the recovery filename visible across playback.
  if (playNow && w.view.message == kPerformanceSaved) w.view.message.clear();
  if (playNow && w.snapshot().position >= w.view.duration - 0.0005) w.reposition(0, true);
  else w.playing.store(playNow ? w.generation.load() : 0);
  w.notify();
}

void PracticePlayer::record(const juce::File& destination) {
  auto& w = *worker;
  std::lock_guard lock(w.control);
  if (!w.enabled || w.view.loading || w.take.load() != Take::idle || destination == juce::File()) return;
  if (!w.rate) {
    w.view.message = kCheckDevice;
    return;
  }
  w.destination = destination;
  w.takeRate = w.rate;
  w.frames.store(0);
  w.shortened.store(false);
  w.view.message.clear();
  w.view.recoveredTake = juce::File();
  w.take.store(Take::opening);
  w.notify();
}

void PracticePlayer::stopRecording() {
  auto& w = *worker;
  auto current = w.take.load();
  while (current == Take::recording || current == Take::opening)
    if (w.take.compare_exchange_weak(current, Take::saving)) break;
  w.notify();
}

void PracticePlayer::mix(juce::AudioBuffer<float>& buffer, bool stereo) noexcept {
  auto& w = *worker;
  const int available = w.playback.getNumReady();
  const auto revision = w.generation.load();
  const auto target = w.level.load();
  stereo = stereo && buffer.getNumChannels() > 1;
  int out = 0;
  for (int j = 0; j < available && out < buffer.getNumSamples(); ++j) {
    int first, n, second, n2;
    w.playback.prepareToRead(1, first, n, second, n2);
    const auto& p = w.packets[first];
    if (p.generation == revision) {
      if (w.playing.load() != revision) break;
      if (w.faded > 0) {
        // A short underrun can end before the fade reaches silence.
        w.gain *= 1.0f - float(w.faded) / kPauseFade;
        w.faded = 0;
      }
      const int count = std::min(p.frames - w.offset, buffer.getNumSamples() - out);
      for (int i = 0; i < count; ++i) {
        w.gain += 0.01f * (target - w.gain);
        const float left = w.gain * p.audio[0][w.offset];
        const float right = w.gain * p.audio[1][w.offset++];
        w.previous[0] = stereo ? left : (left + right) * 0.5f;
        w.previous[1] = stereo ? right : w.previous[0];
        for (int c = 0; c < std::min(2, buffer.getNumChannels()); ++c)
          buffer.addSample(c, out, w.previous[c]);
        ++out;
      }
      const auto ms = static_cast<juce::uint64>(std::llround(1000 * (p.start + w.offset * p.step)));
      w.progress.store((static_cast<juce::uint64>(revision) << 32) |
                       (static_cast<juce::uint64>(p.speed) << 24) | ms);
      if (w.offset < p.frames) break;
      if (p.last) {
        auto expected = revision;
        w.playing.compare_exchange_strong(expected, 0);
      }
    }
    w.offset = 0;
    w.playback.finishedRead(1);
  }
  // Fade on pause or underrun. Resume at the next unconsumed source frame.
  if (w.gain != 0) {
    for (; w.faded < kPauseFade && out < buffer.getNumSamples(); ++w.faded, ++out)
      for (int c = 0; c < std::min(2, buffer.getNumChannels()); ++c)
        buffer.addSample(c, out, w.previous[c] * (1.0f - float(w.faded) / kPauseFade));
    if (w.faded == kPauseFade) w.gain = 0;
  }
}

void PracticePlayer::capture(const juce::AudioBuffer<float>& buffer, bool stereo) noexcept {
  auto& w = *worker;
  if (w.take.load() != Take::recording) return;
  w.capturing.store(true);
  if (w.take.load() == Take::recording) {
    const int count = buffer.getNumSamples();
    if (count > w.captureQueue.getFreeSpace() || count > kMaxTakeFrames - w.frames.load()) {
      w.shortened.store(true);
      w.take.store(Take::saving);
    } else {
      const auto block = w.captureQueue.write(count);
      for (int c = 0; c < 2; ++c) {
        const auto* src = buffer.getReadPointer(stereo && buffer.getNumChannels() > 1 ? c : 0);
        auto* dst = w.captured.getWritePointer(c);
        std::transform(src, src + block.blockSize1, dst + block.startIndex1, safeSample);
        std::transform(src + block.blockSize1, src + count, dst + block.startIndex2, safeSample);
      }
      w.frames.fetch_add(count);
    }
  }
  w.capturing.store(false);
}

}  // namespace t3k
