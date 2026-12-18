#include "../include/InputLoop.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
bool validRate(double hz) { return hz >= 8000 && hz <= 192000; }
constexpr auto invalid = "Choose a mono or stereo WAV, AIFF or MIDI file up to 60 seconds long.";
}

void InputLoop::halt() {
  mode = Mode::stopped;
  active.store(blend > 0);
}

void InputLoop::prepare(double hz) {
  const juce::SpinLock::ScopedLockType guard(lock);
  rate = validRate(hz) ? hz : 0;
  blend = 0;
  halt();
}

void InputLoop::stop() {
  const juce::SpinLock::ScopedLockType guard(lock);
  halt();
}

bool InputLoop::clear(bool output) {
  // A finished output is never touched by the render callback again. Do
  // not interrupt playback just to retire it.
  if (output) {
    if (printing()) return false;
    printed.reset();
    return true;
  }
  Audio retired;
  const juce::SpinLock::ScopedLockType guard(lock);
  if (mode != Mode::stopped || active.load()) return false;
  source.swap(retired);
  return true;
}

InputLoop::Status InputLoop::status() const {
  // Poll without competing for the render lock. Only the message thread
  // replaces clips. A transition out of a write mode publishes its frames.
  const auto current = mode.load();
  const auto frame = display.load();
  const auto length = current == Mode::recording ? frame : (source ? source->frames : 0);
  return {current, rate.load(), source ? length / source->rate : 0.0,
          source ? frame / source->rate : 0.0, source ? source->name : juce::String(),
          current != Mode::waiting && current != Mode::printing && printed && printed->frames > 0,
          source && source->rate == rate.load()};
}

InputLoop::Saved InputLoop::saved(bool output) const {
  const auto& clip = output ? printed : source;
  if (!clip || (output ? printing() : mode == Mode::recording) || !clip->frames) return {};
  return clip;
}

bool InputLoop::record() {
  if (blocked()) return false;
  const auto s = status();
  if (s.mode != Mode::stopped || s.duration > 0 || active.load()) return false;
  const auto hz = s.rate;
  if (!validRate(hz)) return false;
  auto clip = std::make_shared<Clip>(hz, 2, static_cast<int>(hz * maxSeconds), "Recorded input");
  const juce::SpinLock::ScopedLockType guard(lock);
  if (rate != hz || mode != Mode::stopped || (source && source->frames)) return false;
  source.swap(clip);
  cursor = 0;
  display.store(0);
  mode = Mode::recording;
  active.store(true);
  return true;
}

bool InputLoop::load(Audio clip) {
  if (!clip || !validRate(clip->rate) || clip->frames <= 0 ||
      clip->frames > clip->rate * maxSeconds || clip->frames > clip->audio.getNumSamples() ||
      !juce::isPositiveAndBelow(clip->audio.getNumChannels() - 1, 2)) return false;
  const juce::SpinLock::ScopedLockType guard(lock);
  if (rate != clip->rate || mode != Mode::stopped || active.load() || (source && source->frames)) return false;
  source.swap(clip);
  cursor = 0;
  display.store(0);
  return true;
}

bool InputLoop::play() {
  if (blocked()) return false;
  const juce::SpinLock::ScopedLockType guard(lock);
  if (!source || !source->frames || source->rate != rate ||
      (mode != Mode::recording && (mode != Mode::stopped || active.load()))) return false;
  cursor = 0;
  display.store(0);
  mode = Mode::playing;
  active.store(true);
  return true;
}

bool InputLoop::printPass() {
  if (blocked()) return false;
  const auto s = status();
  if (s.mode != Mode::playing || s.hasPrint || !s.compatible) return false;
  auto clip = std::make_shared<Clip>(s.rate, 2, static_cast<int>(std::llround(s.duration * s.rate)), "Output");
  // Only the message thread arms capture. Publish the buffer and countdown
  // together without contending with pass-through or loop playback.
  printed.swap(clip);
  printDelay = -1;
  auto playing = Mode::playing;
  return mode.compare_exchange_strong(playing, Mode::waiting);
}

int InputLoop::input(juce::AudioBuffer<float>& buffer, Route route) {
  if (!active.load() || !buffer.getNumChannels()) return -1;
  const juce::SpinLock::ScopedTryLockType guard(lock);
  if (!guard.isLocked() || !source || rate <= 0) return -1;
  auto& clip = *source;
  const int count = buffer.getNumSamples();
  const bool stopping = mode == Mode::stopped;
  const int channels = std::min(buffer.getNumChannels(), 2);
  if (mode == Mode::recording) {
    const int n = std::min(count, clip.audio.getNumSamples() - clip.frames);
    for (int c = 0; c < 2; ++c)
      clip.audio.copyFrom(c, clip.frames, buffer, std::min(c, channels - 1), 0, n);
    clip.frames += n;
    display.store(clip.frames);
    if (clip.frames == clip.audio.getNumSamples()) halt();
    return -1;
  }
  if (clip.frames == 0) return -1;

  // A short fade on both ends preserves the exact number of frames. A
  // separate ramp changes sources without abruptly cutting the live input.
  const int edge = std::max(1, std::min(clip.frames / 4, static_cast<int>(rate * 0.002)));
  const float step = static_cast<float>(1.0 / (0.005 * rate));
  const auto* l = clip.audio.getReadPointer(0);
  const auto* r = clip.audio.getReadPointer(clip.audio.getNumChannels() - 1);
  if (route == Route::left) r = l;
  if (route == Route::right) l = r;
  auto* dest = buffer.getArrayOfWritePointers();
  int start = mode == Mode::printing ? 0 : -1;
  bool waiting = mode == Mode::waiting;
  for (int i = 0; i < count; ++i) {
    if (waiting) {
      if (printDelay < 0 && !cursor && blend >= 1.0f)
        printDelay = std::max(0, latency.load());
      if (printDelay == 0) {
        mode = Mode::printing;
        waiting = false;
        start = i;
      } else if (printDelay > 0) {
        --printDelay;
      }
    }
    const float gain = static_cast<float>(std::min({cursor, clip.frames - 1 - cursor, edge})) / edge;
    blend = juce::jlimit(0.0f, 1.0f, blend + (stopping ? -step : step));
    const auto mid = (l[cursor] + r[cursor]) * 0.5f;
    for (int c = 0; c < channels; ++c) {
      const auto sample = route == Route::sum ? mid : (c ? r[cursor] : l[cursor]);
      dest[c][i] += blend * (sample * gain - dest[c][i]);
    }
    if (++cursor == clip.frames) cursor = 0;
    if (stopping && blend == 0) {
      active.store(false);
      break;
    }
  }
  display.store(cursor);
  return start;
}

void InputLoop::output(const juce::AudioBuffer<float>& buffer, int offset) {
  if (offset < 0 || offset >= buffer.getNumSamples() || buffer.getNumChannels() == 0) return;
  const juce::SpinLock::ScopedTryLockType guard(lock);
  if (!guard.isLocked() || mode != Mode::printing) return;
  const int n = std::min(buffer.getNumSamples() - offset, source->frames - printed->frames);
  for (int c = 0; c < 2; ++c)
    printed->audio.copyFrom(c, printed->frames, buffer, std::min(c, buffer.getNumChannels()-1), offset, n);
  printed->frames += n;
  if (printed->frames == source->frames) mode = Mode::playing;
}

namespace {
using Clip = InputLoop::Clip;
using Audio = InputLoop::Audio;

bool cancelled() {
  if (const auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob()) return job->shouldExit();
  return false;
}

// A MIDI file is a performance, not a recording. Render notes to a dry
// plucked string off-thread. Never feed song CCs or program changes to the rig.
juce::Result readMidi(const juce::File& file, double rate, Audio& clip) {
  juce::FileInputStream input(file);
  juce::MidiFile midi;
  int type = 0;
  if (!input.openedOk() || file.getSize() > 2 * 1024 * 1024 ||
      !midi.readFrom(input, false, &type) || type == 2 || !midi.getTimeFormat())
    return juce::Result::fail("Choose a type 0 or 1 MIDI file up to 2 MB.");
  // Limit work before JUCE walks the tempo map once per event.
  int events = 0, changes = 0;
  const auto complex = juce::Result::fail("Choose a simpler MIDI part.");
  for (int t = 0; t < midi.getNumTracks(); ++t) {
    auto& track = *midi.getTrack(t);
    if ((events += track.getNumEvents()) > 32768 || cancelled()) return complex;
    for (int i = 0; i < track.getNumEvents(); ++i) {
      const auto& m = track.getEventPointer(i)->message;
      if ((m.isTempoMetaEvent() || m.isTimeSignatureMetaEvent()) && ++changes > 512) return complex;
    }
  }
  midi.convertTimestampTicksToSeconds();
  const auto duration = midi.getLastTimestamp();
  if (!std::isfinite(duration) || duration <= 0 || duration > InputLoop::maxSeconds)
    return juce::Result::fail(invalid);

  const int count = juce::roundToInt(duration * rate);
  if (!count) return juce::Result::fail(invalid);
  auto rendered = std::make_shared<Clip>(rate, 1, count, file.getFileName());
  rendered->audio.clear();
  auto* out = rendered->audio.getWritePointer(0);
  int notes = 0;
  juce::int64 remaining = static_cast<juce::int64>(count) * 32;
  for (int t = 0; t < midi.getNumTracks(); ++t) {
    auto& track = *midi.getTrack(t);
    // Pair backwards in one pass. A retrigger releases the previous note.
    std::array<double, 16 * 128> ends;
    ends.fill(duration);
    for (int i = track.getNumEvents(); --i >= 0;) {
      const auto& message = track.getEventPointer(i)->message;
      if (!message.isNoteOnOrOff()) continue;
      if (!juce::isPositiveAndBelow(message.getNoteNumber(), 128) || message.getChannel() < 1) continue;
      auto& next = ends[static_cast<size_t>((message.getChannel() - 1) * 128 + message.getNoteNumber())];
      const double begin = message.getTimeStamp();
      const double end = std::exchange(next, begin);
      if (!message.isNoteOn()) continue;
      if (!(begin >= 0 && end <= duration && end > begin)) continue;
      const double hz = juce::MidiMessage::getMidiNoteInHertz(message.getNoteNumber());
      if (hz > rate * 0.4) continue;
      const int start = juce::roundToInt(begin * rate);
      const int stop = juce::roundToInt(end * rate);
      if (start == stop) continue;
      const int last = std::min(count, stop + static_cast<int>(rate * 0.04));
      if (++notes > 8192 || (remaining -= last - start) < 0)
        return juce::Result::fail("Choose a simpler MIDI part.");
      const double step = juce::MathConstants<double>::twoPi * hz / rate;
      const double decay = std::exp(-2.2 / rate);
      double level = 0.24 * message.getFloatVelocity();
      for (int j = start; j < last; ++j) {
        if ((j & 8191) == 0 && cancelled()) return complex;
        const double phase = (j - start) * step;
        const double attack = std::min(1.0, (j - start) / (rate * 0.003));
        const double tail = j < stop ? 1.0 : (last - j) / static_cast<double>(last - stop);
        const double string = std::sin(phase) + (hz < rate * 0.15 ? 0.32 * std::sin(2 * phase) +
                                                                    0.12 * std::sin(3 * phase) : 0.0);
        out[j] += static_cast<float>(string * level * attack * tail);
        level *= decay;
      }
    }
  }
  if (!notes) return juce::Result::fail("No playable MIDI notes.");
  const float peak = rendered->audio.getMagnitude(0, count);
  if (peak > 0.7f) rendered->audio.applyGain(0.7f / peak);
  rendered->frames = count;
  clip = std::move(rendered);
  return juce::Result::ok();
}

// Centred, windowed sinc for offline files. Scale the passband down before
// decimation. Looking both ways avoids shifting the attack or losing the tail.
bool convertRate(const juce::AudioBuffer<float>& in, double ratio, juce::AudioBuffer<float>& out) {
  constexpr int phases = 512;
  const double scale = std::max(1.0, ratio);
  const double cutoff = 0.94 / scale;
  const int radius = static_cast<int>(std::ceil(24 * scale));
  juce::AudioBuffer<float> table(phases, 2 * radius);
  for (int phase = 0; phase < phases; ++phase) {
    auto* taps = table.getWritePointer(phase);
    double sum = 0;
    for (int j = 0; j < 2 * radius; ++j) {
      const double x = juce::MathConstants<double>::pi * (j + 1 - radius - double(phase) / phases);
      const auto weight = (x == 0 ? cutoff : std::sin(x * cutoff) / x) *
                          (0.5 + 0.5 * std::cos(x / radius));
      taps[j] = static_cast<float>(weight);
      sum += weight;
    }
    juce::FloatVectorOperations::multiply(taps, static_cast<float>(1.0 / sum), 2 * radius);
  }
  for (int c = 0; c < in.getNumChannels(); ++c) {
    const auto* src = in.getReadPointer(c);
    auto* dest = out.getWritePointer(c);
    for (int i = 0; i < out.getNumSamples(); ++i) {
      if ((i & 8191) == 0 && cancelled()) return false;
      const auto pos = std::llround(i * ratio * phases);
      const int first = static_cast<int>(pos / phases) - radius + 1;
      const auto* taps = table.getReadPointer(static_cast<int>(pos % phases));
      float value = 0;
      const int limit = std::min(radius * 2, in.getNumSamples() - first);
      for (int j = std::max(0, -first); j < limit; ++j) value += taps[j] * src[first + j];
      dest[i] = value;
    }
  }
  return true;
}
}  // namespace

juce::Result InputLoop::read(const juce::File& file, double hz, Audio& result) {
  if (!validRate(hz)) return juce::Result::fail("Start the audio device first.");
  if (file.hasFileExtension("mid;midi")) return readMidi(file, hz, result);
  juce::AudioFormatManager formats;
  formats.registerFormat(new juce::WavAudioFormat(), true);
  formats.registerFormat(new juce::AiffAudioFormat(), false);
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
  if (!reader || !validRate(reader->sampleRate) || reader->numChannels < 1 || reader->numChannels > 2 ||
      reader->lengthInSamples <= 0 || reader->lengthInSamples > reader->sampleRate * maxSeconds)
    return juce::Result::fail(invalid);
  const int n = static_cast<int>(reader->lengthInSamples);
  const auto ratio = reader->sampleRate / hz;
  const int count = juce::roundToInt(n / ratio);
  if (count < 1) return juce::Result::fail(invalid);
  auto clip = std::make_shared<Clip>(hz, static_cast<int>(reader->numChannels), count, file.getFileName());
  juce::AudioBuffer<float> original;
  if (hz != reader->sampleRate) original.setSize(clip->audio.getNumChannels(), n);
  auto& decoded = original.getNumSamples() ? original : clip->audio;
  for (int i = 0; i < n; i += 8192) {
    const int size = std::min(n - i, 8192);
    if (cancelled() || !reader->read(&decoded, i, size, i, true, true)) return juce::Result::fail(invalid);
    for (int c = 0; c < decoded.getNumChannels(); ++c) {
      const auto* data = decoded.getReadPointer(c, i);
      for (int f = 0; f < size; ++f)
        if (!std::isfinite(data[f]) || std::abs(data[f]) > 64.0f)
          return juce::Result::fail("The audio contains invalid samples.");
    }
  }
  if (original.getNumSamples() && !convertRate(original, ratio, clip->audio))
    return juce::Result::fail("Import cancelled.");
  clip->frames = count;
  result = std::move(clip);
  return juce::Result::ok();
}

juce::Result InputLoop::write(const juce::File& file, const Clip& clip) {
  const auto failed = juce::Result::fail("Could not save. Check the destination and try again.");
  if (clip.frames <= 0 || !validRate(clip.rate) || clip.frames > clip.audio.getNumSamples()) return failed;
  juce::TemporaryFile temp(file);
  juce::WavAudioFormat format;
  {
    auto stream = temp.getFile().createOutputStream();
    if (!stream || !stream->openedOk()) return failed;
    auto& fileOut = *stream;
    std::unique_ptr<juce::OutputStream> out = std::move(stream);
    auto writer = format.createWriterFor(out, juce::AudioFormatWriterOptions()
        .withSampleRate(clip.rate).withNumChannels(clip.audio.getNumChannels()).withBitsPerSample(32));
    if (!writer) return failed;
    for (int i = 0; i < clip.frames; i += 8192)
      if (!writer->writeFromAudioSampleBuffer(clip.audio, i, std::min(8192, clip.frames - i))) return failed;
    if (!writer->flush() || fileOut.getStatus().failed()) return failed;
  }
  return temp.overwriteTargetFileWithTemporary() ? juce::Result::ok() : failed;
}
