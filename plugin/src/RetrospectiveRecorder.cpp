#include "RetrospectiveRecorder.h"
#include "PresetFile.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <new>

namespace t3k {

namespace {
constexpr const char* kFiles[] = {"DI.wav", "Processed.wav", "At save.t3kpreset", "Take.json"};

// JUCE createDirectory succeeds for an existing directory too. Claim a
// fresh one exclusively before writing anything, even with two instances
// saving into the same folder in the same second.
bool claimFolder(const juce::File& dir) {
  std::error_code error;
#if JUCE_WINDOWS
  const std::filesystem::path path(dir.getFullPathName().toWideCharPointer());
#else
  const std::filesystem::path path(dir.getFullPathName().toRawUTF8());
#endif
  return std::filesystem::create_directory(path, error);
}

void removeTakeFiles(const juce::File& dir) {
  for (const auto* name : kFiles) dir.getChildFile(name).deleteFile();
  dir.deleteFile();  // only succeeds if empty
}
}  // namespace

RetrospectiveRecorder::~RetrospectiveRecorder() {
  if (writer.joinable()) writer.join();
}

std::future<RetrospectiveRecorder::Export> RetrospectiveRecorder::exportTake(
    std::shared_ptr<const Take> take, const juce::File& directory,
    std::shared_ptr<juce::TemporaryFile> archive) {
  const juce::ScopedLock lock(controls);
  if (!take || writing.load()) return {};
  if (writer.joinable()) writer.join();
  std::packaged_task<Export()> job([this, take = std::move(take), directory, archive = std::move(archive)] {
    // Drop the busy flag before the future becomes ready, including on an
    // exception, so a failed write can be retried immediately.
    const juce::ScopeGuard done{[this] { writing.store(false); }};
    if (archive) return Export{archive->getFile(), take->writeZip(archive->getFile())};
    const auto name = "TONE3000-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
    const auto target = directory.getNonexistentChildFile(name, {});
    return Export{target, take->writeFolder(target)};
  });
  auto result = job.get_future();
  writing.store(true);
  try {
    writer = std::thread(std::move(job));
  } catch (const std::system_error&) {
    writing.store(false);
    return {};
  }
  return result;
}

void RetrospectiveRecorder::prepare(double sampleRate) {
  const juce::ScopedLock lock(controls);
  // WAV stores an integer sample rate. Refuse an unusable host format
  // before doing any length arithmetic or promising a duration in the UI.
  rate = sampleRate >= 1 && sampleRate <= 384000 && std::floor(sampleRate) == sampleRate
             ? static_cast<int>(sampleRate)
             : 0;
  if (ring && rate != ring->rate) stop();
}

void RetrospectiveRecorder::suspend() {
  // A latency change can make the host deactivate and prepare the same
  // processor again. Keep its history but refuse new arms while suspended.
  const juce::ScopedLock lock(controls);
  rate = 0;
}

juce::Result RetrospectiveRecorder::start(int seconds) {
  const juce::ScopedLock lock(controls);
  if (writing.load()) return juce::Result::fail("Wait for the previous take to finish saving.");
  if (ring) return juce::Result::fail("Stop and clear the current recording first.");
  if (rate == 0) return juce::Result::fail("Start audio at a supported sample rate first.");
  if (seconds < 15 || seconds > 180)
    return juce::Result::fail("Choose a duration between 15 and 180 seconds.");

  // Two stereo taps. Pre-touch every page outside processBlock. Mono only
  // exports the one channel actually supplied by the host.
  // Files on iOS needs a ZIP. JUCE buffers one complete WAV during export.
#if JUCE_IOS
  constexpr size_t maxMiB = 120;
#else
  constexpr size_t maxMiB = 192;
#endif
  constexpr size_t maxBytes = maxMiB * 1024 * 1024;
  const auto capacity = rate * seconds;
  const auto size = static_cast<size_t>(capacity) * 4;
  if (size > maxBytes / sizeof(float))
    return juce::Result::fail("This exceeds " + juce::String(static_cast<int>(maxMiB)) +
                              " MiB. Choose a shorter duration.");
  auto take = std::make_unique<Take>();
  take->samples.reset(new (std::nothrow) float[size]);
  if (!take->samples) return juce::Result::fail("Not enough memory. Choose a shorter duration.");
  std::fill_n(take->samples.get(), size, 0.0f);
  take->rate = rate;
  take->capacity = capacity;
  ring = std::move(take);
  armed.store(true);
  return juce::Result::ok();
}

std::unique_ptr<RetrospectiveRecorder::Take> RetrospectiveRecorder::stop() {
  const juce::ScopedLock lock(controls);
  armed.store(false);
  std::unique_ptr<Take> take;
  {
    // At most the in-flight block can own the gate. Subsequent callbacks
    // see armed == false and go straight through.
    const juce::SpinLock::ScopedLockType guard(boundary);
    elapsed.store(0);
    take = std::move(ring);
  }
  if (take && take->count == 0) return {};
  return take;
}

RetrospectiveRecorder::Block::Block(RetrospectiveRecorder& recorder,
                                    const juce::AudioBuffer<float>& input,
                                    juce::AudioProcessor& host) noexcept
    : owner(recorder), buffer(input) {
  if (!owner.armed.load() || host.isNonRealtime() || buffer.getNumSamples() == 0 ||
      buffer.getNumChannels() < 1 || buffer.getNumChannels() > 2 || !owner.boundary.tryEnter())
    return;
  // Stop may have won the race after the fast path above.
  if (!owner.armed.load()) {
    owner.boundary.exit();
    return;
  }
  take = owner.ring.get();
  if (take->channels != buffer.getNumChannels()) {
    take->channels = buffer.getNumChannels();
    take->next = take->count = 0;
  }
  take->copy(buffer, 0);
  take->bpm = 0;
  if (auto* playHead = host.getPlayHead())
    if (auto position = playHead->getPosition())
      if (auto tempo = position->getBpm(); tempo && *tempo > 0 && std::isfinite(*tempo))
        take->bpm = *tempo;
}

RetrospectiveRecorder::Block::~Block() noexcept {
  if (!take) return;
  take->copy(buffer, 2);
  const int length = std::min(buffer.getNumSamples(), take->capacity);
  take->next = (take->next + length) % take->capacity;
  take->count = std::min(take->count + length, take->capacity);
  // A nonempty sub-millisecond take is saveable. Only show the full
  // duration after the last sample of the window has arrived.
  owner.elapsed.store(std::max(1, static_cast<int>(1000LL * take->count / take->rate)));
  owner.boundary.exit();
}

void RetrospectiveRecorder::Take::copy(const juce::AudioBuffer<float>& buffer, int firstChannel) noexcept {
  const int length = std::min(buffer.getNumSamples(), capacity);
  const int first = std::min(length, capacity - next);
  for (int ch = 0; ch < channels; ++ch) {
    const auto* src = buffer.getReadPointer(ch, buffer.getNumSamples() - length);
    auto* dest = samples.get() + (firstChannel + ch) * capacity;
    std::copy_n(src, first, dest + next);
    std::copy_n(src + first, length - first, dest);
  }
}

bool RetrospectiveRecorder::Take::writeWave(const juce::File& file, int firstChannel) const {
  juce::WavAudioFormat format;
  const auto options = juce::AudioFormatWriterOptions()
                           .withSampleRate(rate)
                           .withNumChannels(channels)
                           .withBitsPerSample(32);
  auto fileStream = file.createOutputStream();
  if (!fileStream) return false;
  auto& output = *fileStream;
  std::unique_ptr<juce::OutputStream> out = std::move(fileStream);
  auto writer = format.createWriterFor(out, options);
  if (!writer) return false;
  auto* base = samples.get() + firstChannel * capacity;
  float* pointers[] = {base, base + capacity};
  const juce::AudioBuffer<float> view(pointers, channels, capacity);
  // Keep the interleaving scratch small even for a long stereo recording.
  int cursor = count == capacity ? next : 0;
  for (int remaining = count; remaining > 0;) {
    const int chunk = std::min({remaining, capacity - cursor, 8192});
    if (!writer->writeFromAudioSampleBuffer(view, cursor, chunk)) return false;
    cursor = (cursor + chunk) % capacity;
    remaining -= chunk;
  }
  if (!writer->flush() || output.getStatus().failed()) return false;
  writer.reset();
  // The final header rewrite may itself fail, e.g. on a full disk.
  if (file.getSize() < 44 + 4LL * channels * count) return false;
  auto stream = file.createInputStream();
  if (!stream) return false;
  std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(stream.release(), true));
  return reader && reader->usesFloatingPointData && reader->lengthInSamples == count &&
         reader->numChannels == static_cast<unsigned>(channels) && reader->sampleRate == rate;
}

juce::Result RetrospectiveRecorder::Take::writeFolder(const juce::File& dir) const {
  if (count == 0 || !preset.hasType(presetfile::kTag))
    return juce::Result::fail("There is no take to save.");
  if (!claimFolder(dir)) return juce::Result::fail("Choose a writable folder and try again.");
  juce::DynamicObject::Ptr details = new juce::DynamicObject();
  details->setProperty("sampleRate", rate);
  details->setProperty("channels", channels);
  details->setProperty("frames", count);
  details->setProperty("latencySamplesAtSave", latencySamplesAtSave);
  if (bpm > 0) details->setProperty("bpmAtEnd", bpm);
  details->setProperty("presetAtSave", kFiles[2]);
  if (!writeWave(dir.getChildFile(kFiles[0]), 0) || !writeWave(dir.getChildFile(kFiles[1]), 2) ||
      !presetfile::write(dir.getChildFile(kFiles[2]), preset) ||
      !dir.getChildFile(kFiles[3]).replaceWithText(juce::JSON::toString(juce::var(details.get())))) {
    removeTakeFiles(dir);
    return juce::Result::fail("Could not save the take. Check free space and try again.");
  }
  return juce::Result::ok();
}

// iOS exports a copy of a single document through the native Files picker.
juce::Result RetrospectiveRecorder::Take::writeZip(const juce::File& archive) const {
  const auto dir = archive.getSiblingFile(juce::Uuid().toString());
  if (auto result = writeFolder(dir); result.failed()) return result;
  juce::ZipFile::Builder zip;
  for (const auto* name : kFiles) zip.addFile(dir.getChildFile(name), 0, name);
  bool ok = false;
  if (!archive.exists()) {
    {
      juce::FileOutputStream stream(archive);
      if (stream.openedOk()) {
        ok = zip.writeToStream(stream, nullptr);
        stream.flush();
        ok = ok && stream.getStatus().wasOk();
      }
    }
    if (!ok) archive.deleteFile();
  }
  removeTakeFiles(dir);
  return ok ? juce::Result::ok() : juce::Result::fail("Could not prepare the take for export.");
}

}  // namespace t3k
