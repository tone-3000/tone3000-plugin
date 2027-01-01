// Loudness match tests
//
// The measured output trim (LoudnessMatch.h) and what the processor builds on
// it: the reference, the match, and the A/B compare slots.
//
//   LoudnessMatchTest            the meter reads BS.1770 loudness at every
//                                host rate and weighs frequencies like the
//                                standard's curve, counts only what was
//                                played (an idle rig times out, rests do not
//                                dilute a phrase) while its peak covers the
//                                rests too, reads through a trim and starts
//                                over when the output setting moves, and the
//                                trim decision stops at the ceiling and at
//                                its range, saying so when even that clips.
//   LoudnessMatchProcessorTest   through the real processor: a reference then
//                                a match levels a quieter tone, the tap hears
//                                the Output level, a match stops where the
//                                output would clip, a trim with the power off
//                                changes nothing, a trim change glides, Output
//                                and the trim move as one gain (no overshoot,
//                                on a host recall or through a preset / state
//                                splice with audio running), a measurement is
//                                refused on a rig that is loading or offline
//                                and dropped when the rig moves before its
//                                result is collected, the meter reads the
//                                trimmed level, and the state contracts
//                                (defaults, old states, presets, project
//                                state, the machine default and what it
//                                refuses to read).
//   CompareSlotTest              two rigs flip with their own trims and
//                                chains, a live flip is staged, visible to a
//                                poll by revision and stands down when
//                                flipped back, a project restore drops the
//                                slots.
//
// Not pinned here: that a flip of an untouched rig skips its capture (it has
// no observable but the time it saves; the flips above pass with or without
// it), and whether two matched tones feel equally loud, which is a by-ear
// item. The tests pin the measurement to the standard it implements.
#include "LoudnessMatch.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kBlock = 512;
constexpr double kToneHz = 1000.0;
// One cycle of the test tone at the chain rate: a window this long always
// holds a crest.
constexpr int kCycle = 48;

// A sine whose phase carries from call to call through `start`.
std::vector<float> tone(int frames, float amplitude, int start = 0, double hz = kToneHz,
                        double fs = kFs) {
  std::vector<float> x(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i)
    x[static_cast<size_t>(i)] =
        amplitude * static_cast<float>(std::sin(2.0 * kPi * hz * (start + i) / fs));
  return x;
}

int framesFor(double seconds, double fs = kFs) {
  return static_cast<int>(seconds * fs) / kBlock * kBlock;
}

float gainOf(double decibels) { return static_cast<float>(std::pow(10.0, decibels / 20.0)); }

double rmsDb(const std::vector<float>& v) {
  double sum = 0.0;
  for (const float s : v)
    sum += static_cast<double>(s) * s;
  return 10.0 * std::log10(std::max(sum / static_cast<double>(std::max<size_t>(1, v.size())), 1e-30));
}

float peakOf(const std::vector<float>& v) {
  float peak = 0.0f;
  for (const float s : v)
    peak = std::max(peak, std::abs(s));
  return peak;
}

// The quietest cycle's crest: a dip in the level shows here, where the
// overall peak would hide it.
float quietestCycle(const std::vector<float>& v) {
  float quietest = 1.0e9f;
  for (size_t at = 0; at + kCycle <= v.size(); at += kCycle) {
    float crest = 0.0f;
    for (size_t i = at; i < at + kCycle; ++i)
      crest = std::max(crest, std::abs(v[i]));
    quietest = std::min(quietest, crest);
  }
  return quietest;
}

// The largest move from one sample to the next, starting from `previous`.
float steepestStep(const std::vector<float>& v, float previous) {
  float worst = 0.0f;
  for (const float s : v) {
    worst = std::max(worst, std::abs(s - previous));
    previous = s;
  }
  return worst;
}

// The steepest a tone of this level ever moves on its own, per sample.
float toneSlope(float level) { return level * static_cast<float>(2.0 * kPi * kToneHz / kFs); }

// Streams `output` past the tap while the meter hears `input` as the
// instrument, both on `channels` identical channels. `trimInOutput` is the
// trim the output is said to carry. The reading, when the window closed on
// one.
std::optional<LoudnessMatch::Reading> readThrough(LoudnessMatch& meter,
                                                  const std::vector<float>& output,
                                                  const std::vector<float>& input,
                                                  int channels = 2, float trimInOutput = 1.0f,
                                                  int blockSize = kBlock) {
  juce::AudioBuffer<float> out(channels, blockSize), in(channels, blockSize);
  for (size_t off = 0; off + blockSize <= output.size(); off += blockSize) {
    for (int ch = 0; ch < channels; ++ch) {
      out.copyFrom(ch, 0, output.data() + off, blockSize);
      in.copyFrom(ch, 0, input.data() + off, blockSize);
    }
    meter.noteInput(in);
    meter.measure(out, trimInOutput);
  }
  LoudnessMatch::Reading reading;
  if (meter.takeReading(reading))
    return reading;
  return std::nullopt;
}

// A fresh window over a signal that is its own instrument.
std::optional<LoudnessMatch::Reading> readingOf(const std::vector<float>& signal, int channels = 2,
                                                double fs = kFs) {
  LoudnessMatch meter;
  meter.prepare(fs);
  meter.arm();
  return readThrough(meter, signal, signal, channels);
}

}  // namespace

// EBU Tech 3341's first conformance case: a stereo 1 kHz sine at -23 dBFS
// reads -23.0 LUFS. The filters are designed per host rate, so it has to
// hold at each of them.
TEST(LoudnessMatchTest, ReadsAStereoToneAtItsBs1770Level) {
  for (const double fs : {44100.0, 48000.0, 96000.0}) {
    SCOPED_TRACE("host rate " + std::to_string(fs));
    const auto reading = readingOf(tone(framesFor(5.0, fs), gainOf(-23.0), 0, kToneHz, fs), 2, fs);
    ASSERT_TRUE(reading.has_value()) << "five seconds of tone must close the window";
    EXPECT_NEAR(reading->loudnessLufs, -23.0, 0.1);
    EXPECT_NEAR(reading->peakDb, -23.0f, 0.1f);
  }
}

TEST(LoudnessMatchTest, PlayingAndRestsAreIndependentOfCallbackLength) {
  const auto signal = tone(4 * 48000, 0.1f);
  const auto shortBlocks = readingOf(signal);
  ASSERT_TRUE(shortBlocks.has_value());
  LoudnessMatch meter;
  meter.prepare(kFs);
  meter.arm();
  const auto large = readThrough(meter, signal, signal, 2, 1.0f, 48000);
  ASSERT_TRUE(large.has_value());
  EXPECT_NEAR(large->loudnessLufs, shortBlocks->loudnessLufs, 1e-8);
  EXPECT_FLOAT_EQ(large->peakDb, shortBlocks->peakDb);

  // A note right at the end of each second cannot qualify the preceding
  // silence. Compare progress with hops that straddle short callbacks.
  std::vector<float> notes(signal.size());
  for (size_t i = 47999; i < notes.size(); i += 48000)
    notes[i] = 0.1f;
  meter.arm();
  EXPECT_FALSE(readThrough(meter, signal, notes).has_value());
  const float partial = meter.progress();
  EXPECT_GT(partial, 0.0f);
  meter.arm();
  EXPECT_FALSE(readThrough(meter, signal, notes, 2, 1.0f, 48000).has_value());
  EXPECT_FLOAT_EQ(meter.progress(), partial);
}

// A reference taken on a stereo track has to mean the same on a mono one.
TEST(LoudnessMatchTest, AMonoBusReadsLikeTheSameToneInStereo) {
  const auto signal = tone(framesFor(5.0), 0.1f);
  const auto stereo = readingOf(signal, 2);
  const auto mono = readingOf(signal, 1);
  ASSERT_TRUE(stereo.has_value());
  ASSERT_TRUE(mono.has_value());
  EXPECT_NEAR(mono->loudnessLufs, stereo->loudnessLufs, 0.01);
}

// What makes it a loudness and not a level: at one amplitude the K curve
// lifts the presence range (+4 dB shelf) and rolls the lows off (38 Hz
// highpass), by the standard's amounts relative to 1 kHz.
TEST(LoudnessMatchTest, WeighsFrequenciesLikeTheKCurve) {
  const auto at = [](double hz) {
    const auto reading = readingOf(tone(framesFor(5.0), 0.1f, 0, hz));
    EXPECT_TRUE(reading.has_value());
    return reading.has_value() ? reading->loudnessLufs : 0.0;
  };
  const double mid = at(1000.0);
  EXPECT_NEAR(at(10000.0) - mid, 3.3, 0.5);
  EXPECT_NEAR(at(100.0) - mid, -1.9, 0.5);
  EXPECT_LT(at(40.0) - mid, -5.5) << "the highpass corner is 6 dB down";
}

// A high-gain capture hisses with nobody playing. Whatever the output does,
// a window the instrument never played into has nothing to report.
TEST(LoudnessMatchTest, NothingPlayedNothingMeasured) {
  LoudnessMatch meter;
  meter.prepare(kFs);
  meter.arm();
  const int frames = framesFor(LoudnessMatch::kTimeoutSeconds + 1.0);
  const auto reading =
      readThrough(meter, tone(frames, 0.2f), std::vector<float>(static_cast<size_t>(frames), 0.0f));
  EXPECT_FALSE(reading.has_value());
  EXPECT_TRUE(meter.takeTimeout()) << "the window gives up instead of listening forever";
  EXPECT_EQ(meter.phase(), LoudnessMatch::Phase::Idle);
  EXPECT_FALSE(meter.takeTimeout()) << "a timeout is reported once";
}

namespace {

// A take built stretch by stretch: what the rig put out and what the
// instrument played, each at its own level (a rest is an input level of 0).
struct Phrases {
  std::vector<float> output, input;
  int position = 0;
  void append(int frames, float outLevel, float inLevel) {
    const auto out = tone(frames, outLevel, position);
    const auto in = tone(frames, inLevel, position);
    output.insert(output.end(), out.begin(), out.end());
    input.insert(input.end(), in.begin(), in.end());
    position += frames;
  }
};

}  // namespace

// Two phrases with a long rest between them read as the phrases, not as
// their average with the rest: plain averaging would land 2.4 dB low.
TEST(LoudnessMatchTest, RestsBetweenPhrasesDoNotDiluteTheReading) {
  const float amplitude = 0.1f;
  Phrases take;
  take.append(framesFor(2.0), amplitude, amplitude);
  take.append(framesFor(3.0), gainOf(-60.0), 0.0f);  // the rig's hiss, nobody playing
  take.append(framesFor(2.0), amplitude, amplitude);

  LoudnessMatch meter;
  meter.prepare(kFs);
  meter.arm();
  const auto reading = readThrough(meter, take.output, take.input);
  ASSERT_TRUE(reading.has_value());
  EXPECT_NEAR(reading->loudnessLufs, 20.0 * std::log10(amplitude), 0.5);
  EXPECT_NEAR(reading->peakDb, 20.0f * std::log10(amplitude), 0.1f);
}

// Headroom is about the loudest sample the trim will ever scale, and that
// one can come after the hand has left the strings: an IR's late reflection.
// It does not count as playing, but its peak counts.
TEST(LoudnessMatchTest, PeaksCountEvenWhileTheInstrumentRests) {
  const float amplitude = 0.1f, late = 0.5f;
  Phrases take;
  take.append(framesFor(2.0), amplitude, amplitude);
  // Well past the hold that keeps the phrase's own tail in: a burst in the
  // output alone.
  take.append(framesFor(0.8), 0.0f, 0.0f);
  take.append(framesFor(0.05), late, 0.0f);
  take.append(framesFor(0.65), 0.0f, 0.0f);
  take.append(framesFor(2.0), amplitude, amplitude);

  LoudnessMatch meter;
  meter.prepare(kFs);
  meter.arm();
  const auto reading = readThrough(meter, take.output, take.input);
  ASSERT_TRUE(reading.has_value());
  EXPECT_NEAR(reading->peakDb, 20.0f * std::log10(late), 0.1f);
  EXPECT_NEAR(reading->loudnessLufs, 20.0 * std::log10(amplitude), 0.5)
      << "the burst is nobody's playing: it stays out of the loudness";
}

TEST(LoudnessMatchTest, ProgressFollowsThePlayingAndCancelEndsIt) {
  LoudnessMatch meter;
  meter.prepare(kFs);
  EXPECT_EQ(meter.phase(), LoudnessMatch::Phase::Idle);
  EXPECT_FLOAT_EQ(meter.progress(), 0.0f);

  meter.arm();
  const auto half = tone(framesFor(2.0), 0.1f);
  EXPECT_FALSE(readThrough(meter, half, half).has_value());
  EXPECT_EQ(meter.phase(), LoudnessMatch::Phase::Listening);
  EXPECT_GT(meter.progress(), 0.3f);
  EXPECT_LT(meter.progress(), 0.8f);

  meter.cancel();
  EXPECT_EQ(meter.phase(), LoudnessMatch::Phase::Idle);
  const auto more = tone(framesFor(4.0), 0.1f);
  EXPECT_FALSE(readThrough(meter, more, more).has_value()) << "a cancelled window stays closed";

  // Re-arming starts over rather than adding to what was heard before.
  meter.arm();
  EXPECT_FLOAT_EQ(meter.progress(), 0.0f);
  EXPECT_TRUE(readThrough(meter, more, more).has_value());
}

// The tap hears the output with the trim in it and reports the tone without
// it. A window is one steady output setting: a different trim, or the output
// gain moving, starts it over rather than averaging two levels.
TEST(LoudnessMatchTest, ReadsThroughATrimAndStartsOverWhenTheOutputMoves) {
  const float amplitude = 0.1f, trim = gainOf(12.0);
  const auto played = tone(framesFor(5.0), amplitude);
  const auto trimmed = tone(framesFor(5.0), amplitude * trim);

  LoudnessMatch meter;
  meter.prepare(kFs);
  meter.arm();
  const auto reading = readThrough(meter, trimmed, played, 2, trim);
  ASSERT_TRUE(reading.has_value());
  EXPECT_NEAR(reading->loudnessLufs, 20.0 * std::log10(amplitude), 0.1);
  EXPECT_NEAR(reading->peakDb, 20.0f * std::log10(amplitude), 0.1f);

  // Two seconds at one trim, then another: the window starts over.
  meter.arm();
  const auto start = tone(framesFor(2.0), amplitude);
  EXPECT_FALSE(readThrough(meter, start, start, 2, 1.0f).has_value());
  const float before = meter.progress();
  ASSERT_GT(before, 0.3f);
  const auto beat = tone(framesFor(0.5), amplitude * trim), beatIn = tone(framesFor(0.5), amplitude);
  EXPECT_FALSE(readThrough(meter, beat, beatIn, 2, trim).has_value());
  EXPECT_LT(meter.progress(), before) << "what was gathered through the other trim is gone";
  const auto rest = readThrough(meter, trimmed, played, 2, trim);
  ASSERT_TRUE(rest.has_value());
  EXPECT_NEAR(rest->loudnessLufs, 20.0 * std::log10(amplitude), 0.1);

  // The processor holds a window off while its output gain is still gliding.
  meter.arm();
  EXPECT_FALSE(readThrough(meter, start, start).has_value());
  ASSERT_GT(meter.progress(), 0.3f);
  meter.holdOff();
  EXPECT_FLOAT_EQ(meter.progress(), 0.0f);
  EXPECT_EQ(meter.phase(), LoudnessMatch::Phase::Listening) << "held off, not cancelled";
}

// Static clipping protection: the trim is whatever the reference asks for,
// up to the gain that would put the loudest sample heard at the ceiling,
// and inside the parameter's range. What it could not give is reported.
TEST(LoudnessMatchTest, TheTrimStopsAtTheCeilingAndAtItsRange) {
  {
    const auto d = LoudnessMatch::decide(-14.0, {-20.0, -12.0f});
    EXPECT_NEAR(d.trimDb, 6.0f, 1e-4f);
    EXPECT_NEAR(d.shortfallDb, 0.0f, 1e-4f);
    EXPECT_FALSE(d.headroomLimited);
    EXPECT_FALSE(d.rangeLimited);
    EXPECT_FALSE(d.clips);
  }
  {
    // Wants +16; the peak at -10 dBFS has 9 dB to the -1 dBFS ceiling.
    const auto d = LoudnessMatch::decide(-14.0, {-30.0, -10.0f});
    EXPECT_NEAR(d.trimDb, 9.0f, 1e-4f);
    EXPECT_NEAR(d.shortfallDb, 7.0f, 1e-4f);
    EXPECT_TRUE(d.headroomLimited);
    EXPECT_FALSE(d.rangeLimited);
    EXPECT_FALSE(d.clips) << "stopping at the ceiling is not clipping";
    EXPECT_LE(-10.0f + d.trimDb, LoudnessMatch::kCeilingDb + 1e-4f);
  }
  {
    // Headroom to spare, but 30 dB is more than the trim has.
    const auto d = LoudnessMatch::decide(-10.0, {-40.0, -60.0f});
    EXPECT_FLOAT_EQ(d.trimDb, LoudnessMatch::kTrimRangeDb);
    EXPECT_NEAR(d.shortfallDb, 6.0f, 1e-4f);
    EXPECT_FALSE(d.headroomLimited);
    EXPECT_TRUE(d.rangeLimited);
    EXPECT_FALSE(d.clips);
  }
  {
    // Cuts are never a headroom question; a 30 dB one runs out of range,
    // leaving the tone over the reference (a negative shortfall).
    const auto d = LoudnessMatch::decide(-40.0, {-10.0, -3.0f});
    EXPECT_FLOAT_EQ(d.trimDb, -LoudnessMatch::kTrimRangeDb);
    EXPECT_NEAR(d.shortfallDb, -6.0f, 1e-4f);
    EXPECT_FALSE(d.headroomLimited);
    EXPECT_TRUE(d.rangeLimited);
    EXPECT_FALSE(d.clips);
  }
  {
    // A tone already over the ceiling is pulled under it, past what the
    // reference asked for.
    const auto d = LoudnessMatch::decide(-10.0, {-12.0, 3.0f});
    EXPECT_NEAR(d.trimDb, -4.0f, 1e-4f);
    EXPECT_TRUE(d.headroomLimited);
    EXPECT_FALSE(d.clips);
  }
  {
    // The static protection has an end: 26 dB over full scale is more than
    // the whole range can pull back. Said, not hidden.
    const auto d = LoudnessMatch::decide(-30.0, {-10.0, 26.0f});
    EXPECT_FLOAT_EQ(d.trimDb, -LoudnessMatch::kTrimRangeDb);
    EXPECT_TRUE(d.rangeLimited);
    EXPECT_TRUE(d.clips);
  }
}

TEST(LoudnessMatchTest, TheTrimIsUnityWhileOffAndAtZeroDb) {
  EXPECT_EQ(LoudnessMatch::trimGain(false, 12.0f), 1.0f);
  EXPECT_EQ(LoudnessMatch::trimGain(true, 0.0f), 1.0f);
  EXPECT_NEAR(LoudnessMatch::trimGain(true, 6.0f), gainOf(6.0), 1e-5f);
  EXPECT_NEAR(LoudnessMatch::trimGain(true, 99.0f), gainOf(LoudnessMatch::kTrimRangeDb), 1e-4f)
      << "a value past the range is the range's end";
}

TEST(LoudnessMatchTest, RoundingAloneCanExhaustHeadroom) {
  // The requested +8.006 fits into +8.008 dB. Nearest (+8.01) does not.
  const auto held = LoudnessMatch::decide(-11.994, {-20.0, -9.008f});
  EXPECT_EQ(held.trimDb, 8.0f);
  EXPECT_NEAR(held.shortfallDb, 0.006, 1e-6);
  EXPECT_TRUE(held.headroomLimited);
  EXPECT_FALSE(held.rangeLimited);
  EXPECT_FALSE(held.clips);

  // Even a small excess must be reported when no more cut is available.
  const auto hot = LoudnessMatch::decide(-30.0, {-10.0, 23.002f});
  EXPECT_EQ(hot.trimDb, -24.0f);
  EXPECT_EQ(hot.shortfallDb, 4.0f);
  EXPECT_TRUE(hot.rangeLimited);
  EXPECT_TRUE(hot.clips);
}

// Processor-level contracts.

namespace {

using Measure = TONE3000Processor::MatchMeasure;

float denormalised(TONE3000Processor& proc, const char* id) {
  auto* p = proc.parameters.getParameter(id);
  return p->convertFrom0to1(p->getValue());
}

void setDenormalised(TONE3000Processor& proc, const char* id, float value) {
  auto* p = proc.parameters.getParameter(id);
  p->setValueNotifyingHost(p->convertTo0to1(value));
}

bool matchEnabled(TONE3000Processor& proc) {
  return proc.parameters.getParameter("matchEnabled")->getValue() >= 0.5f;
}

void setMatchEnabled(TONE3000Processor& proc, bool enabled) {
  proc.parameters.getParameter("matchEnabled")->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
}

// Output is ±24 dB around the parameter's centre.
void setOutputDb(TONE3000Processor& proc, float decibels) {
  proc.parameters.getParameter("outputLevel")->setValueNotifyingHost(0.5f + decibels / 48.0f);
}

std::string field(const juce::var& object, const char* key) {
  return object[key].toString().toStdString();
}

// An empty chain at the chain's own rate: what comes out is what went in,
// times the output stage. A tone's amplitude then stands in for how loud a
// rig is, which is all the match cares about.
struct MatchRig {
  MatchRig() {
    proc.setPlayConfigDetails(2, 2, kFs, kBlock);
    proc.prepareToPlay(kFs, kBlock);
  }

  // Plays a 1 kHz tone on both channels; returns the left output.
  std::vector<float> play(double seconds, float amplitude) {
    const int frames = framesFor(seconds);
    const auto in = tone(frames, amplitude, position);
    position += frames;
    return processStereo(proc, in, kBlock).first;
  }

  // Arms a measurement, plays through its window and returns the verdict.
  juce::var measure(Measure kind, float amplitude) {
    EXPECT_TRUE(proc.startMatchMeasure(kind));
    play(4.5, amplitude);
    return proc.pollMatchMeasure();
  }

  ChainTestProcessor proc;
  int position = 0;
};

void restoreOneBlockRig(ChainTestProcessor& proc, const juce::ValueTree& block) {
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(block, nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
}

void pumpMessages(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

bool pumpUntil(const std::function<bool()>& ready, int timeoutMs = 20000) {
  const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
  while (juce::Time::getMillisecondCounter() < deadline) {
    pumpMessages(10);
    if (ready())
      return true;
  }
  return false;
}

// A device callback loop at realtime pace over a steady tone, so the rig
// counts as playing (a switch between rigs is staged, a splice waits on the
// mute) and every block's peak is on record.
struct LiveAudio {
  static constexpr float kAmplitude = 0.2f;

  explicit LiveAudio(TONE3000Processor& p) : proc(p), thread([this] { run(); }) {}
  ~LiveAudio() {
    stop.store(true);
    thread.join();
  }

  void run() {
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    const auto period = std::chrono::nanoseconds(static_cast<long long>(1e9 * kBlock / kFs));
    auto next = std::chrono::steady_clock::now();
    int position = 0;
    while (!stop.load()) {
      const auto in = tone(kBlock, kAmplitude, position);
      position += kBlock;
      buffer.copyFrom(0, 0, in.data(), kBlock);
      buffer.copyFrom(1, 0, in.data(), kBlock);
      proc.processBlock(buffer, midi);
      const float peak = std::max(buffer.getMagnitude(0, 0, kBlock), buffer.getMagnitude(1, 0, kBlock));
      {
        std::lock_guard<std::mutex> lock(mutex);
        peaks.push_back(peak);
      }
      next += period;
      std::this_thread::sleep_until(next);
    }
  }

  size_t blockCount() {
    std::lock_guard<std::mutex> lock(mutex);
    return peaks.size();
  }
  std::vector<float> peaksFrom(size_t first) {
    std::lock_guard<std::mutex> lock(mutex);
    return {peaks.begin() + static_cast<std::ptrdiff_t>(std::min(first, peaks.size())), peaks.end()};
  }

  TONE3000Processor& proc;
  std::vector<float> peaks;
  std::mutex mutex;
  std::atomic<bool> stop{false};
  std::thread thread;
};

struct TempDir {
  TempDir()
      : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                .getChildFile("t3k-match-tests-" + juce::Uuid().toString())) {
    dir.createDirectory();
  }
  ~TempDir() { dir.deleteRecursively(); }
  juce::File dir;
};

// A project state as the tree it frames, and back: for editing what an
// older build, or a hand, would have written.
juce::ValueTree stateTreeOf(TONE3000Processor& proc) {
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  return juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                       saved.getSize() - 4);
}

void restoreStateTree(TONE3000Processor& proc, const juce::ValueTree& tree) {
  juce::MemoryBlock framed;
  {
    juce::MemoryOutputStream out(framed, false);
    out.write("T3KB", 4);
    tree.writeToStream(out);
  }
  proc.setStateInformation(framed.getData(), static_cast<int>(framed.getSize()));
}

}  // namespace

TEST(LoudnessMatchProcessorTest, DefaultsAreOffAtUnityWithNoReference) {
  TONE3000Processor proc;
  EXPECT_FALSE(matchEnabled(proc));
  EXPECT_FLOAT_EQ(denormalised(proc, "matchTrim"), 0.0f);
  EXPECT_FALSE(proc.getMatchReference().has_value());
  // The trim's range is the DSP's, with 0 dB at the knob's centre.
  auto* trim = proc.parameters.getParameter("matchTrim");
  ASSERT_NE(trim, nullptr);
  EXPECT_EQ(trim->getVersionHint(), 48);
  auto* power = proc.parameters.getParameter("matchEnabled");
  ASSERT_NE(power, nullptr);
  EXPECT_EQ(power->getVersionHint(), 47);
  EXPECT_FLOAT_EQ(trim->convertFrom0to1(0.0f), -LoudnessMatch::kTrimRangeDb);
  EXPECT_FLOAT_EQ(trim->convertFrom0to1(1.0f), LoudnessMatch::kTrimRangeDb);
  EXPECT_NEAR(trim->convertTo0to1(0.0f), 0.5f, 1e-6f);
  EXPECT_EQ(trim->convertFrom0to1(0.5f), 0.0f);
  for (int step = -2400; step <= 2400; ++step) {
    const auto db = static_cast<float>(step) / 100.0f;
    EXPECT_EQ(trim->convertFrom0to1(trim->convertTo0to1(db)), db);
  }
  const juce::var state = proc.getChainState(-1);
  EXPECT_TRUE(state["matchReference"].isVoid());
  EXPECT_EQ(field(state, "compareSlot"), "a");
}

TEST(LoudnessMatchProcessorTest, TheHostStepOnlyRoundsDownWhenNearestWouldExceedHeadroom) {
  TONE3000Processor proc;
  auto* trim = proc.parameters.getParameter("matchTrim");
  ASSERT_NE(trim, nullptr);
  for (int step = -2400; step < 2400; ++step) {
    const float lower = static_cast<float>(step) / 100.0f;
    const float upper = static_cast<float>(step + 1) / 100.0f;
    const double wanted = lower + 0.007;
    const auto ordinary = LoudnessMatch::decide(-42.0 + wanted, {-42.0, -28.0f});
    EXPECT_EQ(ordinary.trimDb, upper);
    EXPECT_FALSE(ordinary.headroomLimited);
    EXPECT_FALSE(ordinary.rangeLimited);

    // At every fractional cap (boosts and cuts), send the result through
    // the same normalisation and snapping as the host gesture.
    const float peak = LoudnessMatch::kCeilingDb - static_cast<float>(wanted);
    const auto limited = LoudnessMatch::decide(-12.0, {-42.0, peak});
    const float published = trim->convertFrom0to1(trim->convertTo0to1(limited.trimDb));
    EXPECT_EQ(published, lower);
    EXPECT_LE(static_cast<double>(peak) + published, LoudnessMatch::kCeilingDb);
    EXPECT_NEAR(limited.shortfallDb, 30.0 - published, 3e-6);
    EXPECT_TRUE(limited.headroomLimited);
    EXPECT_FALSE(limited.rangeLimited);
    EXPECT_FALSE(limited.clips);
  }
}

// The opt-in contract: a trim nobody switched on is not in the signal.
TEST(LoudnessMatchProcessorTest, ATrimWithThePowerOffChangesNothing) {
  MatchRig plain, trimmed;
  setDenormalised(trimmed.proc, "matchTrim", 12.0f);
  const auto a = plain.play(1.0, 0.2f);
  const auto b = trimmed.play(1.0, 0.2f);
  ASSERT_GT(peakOf(a), 0.1f) << "the rig should pass the tone";
  EXPECT_EQ(a, b);
}

TEST(LoudnessMatchProcessorTest, AMatchNeedsAReference) {
  MatchRig rig;
  EXPECT_FALSE(rig.proc.startMatchMeasure(Measure::Match));
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle");
}

TEST(LoudnessMatchProcessorTest, AReferenceThenAMatchLevelsAQuieterTone) {
  MatchRig rig;
  const float loud = 0.2f;

  const juce::var reference = rig.measure(Measure::Reference, loud);
  ASSERT_EQ(field(reference, "state"), "done");
  EXPECT_EQ(field(reference, "kind"), "reference");
  ASSERT_TRUE(rig.proc.getMatchReference().has_value());
  EXPECT_NEAR(*rig.proc.getMatchReference(), 20.0 * std::log10(loud), 0.15);
  EXPECT_NEAR(static_cast<double>(reference["loudness"]), *rig.proc.getMatchReference(), 1e-6);
  EXPECT_NEAR(static_cast<double>(rig.proc.getChainState(-1)["matchReference"]),
              *rig.proc.getMatchReference(), 1e-6);
  EXPECT_TRUE(reference["clips"].isVoid());
  EXPECT_FALSE(matchEnabled(rig.proc)) << "taking a reference changes nothing audible";
  EXPECT_FLOAT_EQ(denormalised(rig.proc, "matchTrim"), 0.0f);
  const double referenceLevel = rmsDb(rig.play(1.0, loud));

  // The same rig 9 dB down stands in for a quieter capture.
  const float quiet = loud * gainOf(-9.0);
  const juce::var match = rig.measure(Measure::Match, quiet);
  ASSERT_EQ(field(match, "state"), "done");
  EXPECT_EQ(field(match, "kind"), "match");
  EXPECT_NEAR(static_cast<double>(match["trimDb"]), 9.0, 0.15);
  EXPECT_TRUE(match["shortDb"].isVoid()) << "nothing held this match back";
  EXPECT_TRUE(match["limit"].isVoid());
  EXPECT_TRUE(match["clips"].isVoid());
  EXPECT_TRUE(matchEnabled(rig.proc)) << "a match switches the stage on";
  EXPECT_NEAR(denormalised(rig.proc, "matchTrim"), 9.0f, 0.15f);

  rig.play(0.5, quiet);  // the trim's glide
  EXPECT_NEAR(rmsDb(rig.play(1.0, quiet)), referenceLevel, 0.15);
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle") << "a result is handed over once";
}

// The reference is the level the player heard, so with a trim in force it
// is the reading plus that trim, and a tone matched to its own reference
// keeps the trim it had.
TEST(LoudnessMatchProcessorTest, AReferenceIsTheLevelHeardTrimIncluded) {
  MatchRig rig;
  setMatchEnabled(rig.proc, true);
  setDenormalised(rig.proc, "matchTrim", 6.0f);
  rig.play(0.5, 0.1f);

  ASSERT_EQ(field(rig.measure(Measure::Reference, 0.1f), "state"), "done");
  ASSERT_TRUE(rig.proc.getMatchReference().has_value());
  EXPECT_NEAR(*rig.proc.getMatchReference(), -20.0 + 6.0, 0.15);

  const juce::var match = rig.measure(Measure::Match, 0.1f);
  ASSERT_EQ(field(match, "state"), "done");
  EXPECT_NEAR(static_cast<double>(match["trimDb"]), 6.0, 0.15);
}

// "The actual output": turn Output down and the match makes it up, because
// the tap sits after the Output level.
TEST(LoudnessMatchProcessorTest, TheTapHearsTheOutputLevel) {
  MatchRig rig;
  ASSERT_EQ(field(rig.measure(Measure::Reference, 0.2f), "state"), "done");

  setOutputDb(rig.proc, -6.0f);
  rig.play(0.5, 0.2f);
  const juce::var match = rig.measure(Measure::Match, 0.2f);
  ASSERT_EQ(field(match, "state"), "done");
  EXPECT_NEAR(static_cast<double>(match["trimDb"]), 6.0, 0.15);
}

TEST(LoudnessMatchProcessorTest, AMatchStopsWhereTheOutputWouldClip) {
  MatchRig rig;
  // A full-scale stereo tone is 0 LUFS: no sine reaches that under the ceiling.
  rig.proc.setMatchReference(0.0, false);
  const float amplitude = gainOf(-12.007);
  const double headroom = LoudnessMatch::kCeilingDb - 20.0 * std::log10(amplitude);

  rig.play(0.5, amplitude);  // let the output settle before the window
  ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Match));
  const auto heard = readingOf(rig.play(4.5, amplitude));
  ASSERT_TRUE(heard.has_value());
  const juce::var match = rig.proc.pollMatchMeasure();
  ASSERT_EQ(field(match, "state"), "done");
  const float applied = denormalised(rig.proc, "matchTrim");
  EXPECT_EQ(static_cast<float>(match["trimDb"]), applied);
  EXPECT_LE(static_cast<double>(heard->peakDb) + applied, LoudnessMatch::kCeilingDb);
  EXPECT_GT(static_cast<double>(heard->peakDb) + applied, LoudnessMatch::kCeilingDb - 0.0101);
  EXPECT_NEAR(static_cast<double>(match["shortDb"]), -(heard->loudnessLufs + applied), 1e-5);
  EXPECT_NEAR(static_cast<double>(match["trimDb"]), headroom, 0.15);
  EXPECT_EQ(field(match, "limit"), "headroom");
  EXPECT_NEAR(static_cast<double>(match["shortDb"]), 1.0, 0.2);
  EXPECT_TRUE(match["clips"].isVoid()) << "stopped at the ceiling, not over it";

  rig.play(0.5, amplitude);
  const auto out = rig.play(1.0, amplitude);
  EXPECT_LE(peakOf(out), gainOf(LoudnessMatch::kCeilingDb) + 0.01f);
  EXPECT_GT(peakOf(out), gainOf(LoudnessMatch::kCeilingDb - 0.5));
}

// A reference taken on a tone that already peaks over the ceiling is one
// most matches will stop short of: the player is told when it is set.
TEST(LoudnessMatchProcessorTest, AReferenceDistinguishesLowHeadroomFromClipping) {
  MatchRig rig;
  for (const float peakDb : {-1.2f, -0.5f, 0.2f}) {
    SCOPED_TRACE(peakDb);
    rig.play(0.5, gainOf(peakDb));
    const juce::var reference = rig.measure(Measure::Reference, gainOf(peakDb));
    ASSERT_EQ(field(reference, "state"), "done");
    EXPECT_EQ(static_cast<bool>(reference["lowHeadroom"]), peakDb > -1.0f && peakDb <= 0.0f);
    EXPECT_EQ(static_cast<bool>(reference["clips"]), peakDb > 0.0f);
  }
}

TEST(LoudnessMatchProcessorTest, SilenceTimesOutAndSetsNothing) {
  MatchRig rig;
  ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Reference));
  rig.play(5.0, 0.0f);
  const juce::var waiting = rig.proc.pollMatchMeasure();
  EXPECT_EQ(field(waiting, "state"), "listening");
  EXPECT_NEAR(static_cast<double>(waiting["progress"]), 0.0, 1e-9);

  rig.play(LoudnessMatch::kTimeoutSeconds, 0.0f);
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "timeout");
  EXPECT_FALSE(rig.proc.getMatchReference().has_value());
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle");
}

TEST(LoudnessMatchProcessorTest, CancelLeavesTheTrimAlone) {
  MatchRig rig;
  rig.proc.setMatchReference(-10.0, false);
  ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Match));
  rig.play(1.0, 0.05f);
  rig.proc.cancelMatchMeasure();
  rig.play(5.0, 0.05f);
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle");
  EXPECT_FLOAT_EQ(denormalised(rig.proc, "matchTrim"), 0.0f);
  EXPECT_FALSE(matchEnabled(rig.proc));
}

// A reading belongs to the rig it was taken from. A quiet tone measured,
// then Output raised before the result is collected: the +16 dB trim that
// window computed would land on a rig that is now 12 dB louder. Dropped.
TEST(LoudnessMatchProcessorTest, ARigThatMovedBeforeTheResultIsCollectedKeepsItsTrim) {
  {
    MatchRig rig;
    rig.proc.setMatchReference(-10.0, false);
    ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Match));
    rig.play(4.5, 0.05f);  // the window has closed on its reading
    setOutputDb(rig.proc, 12.0f);
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "changed");
    EXPECT_FLOAT_EQ(denormalised(rig.proc, "matchTrim"), 0.0f);
    EXPECT_FALSE(matchEnabled(rig.proc));
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle") << "said once";
  }
  {
    // A block's own Out is not a host parameter. Don't wait for the UI's
    // gesture-settle timer before dropping a reading from the previous rig.
    MatchRig rig;
    restoreOneBlockRig(rig.proc, makeIrBlockTree("cab", 1, 100));
    ASSERT_TRUE(waitForChainLoaded(rig.proc));
    rig.proc.setMatchReference(-10.0, false);
    ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Match));
    rig.play(4.5, 0.05f);
    ASSERT_TRUE(rig.proc.setBlockParam("cab", "outputGain", 1.0));
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "changed");
    EXPECT_FLOAT_EQ(denormalised(rig.proc, "matchTrim"), 0.0f);
    EXPECT_FALSE(matchEnabled(rig.proc));
  }
  {
    // Even non-preset automation can affect the window without leaving a
    // different value behind for the next poll.
    MatchRig rig;
    auto* solo = rig.proc.parameters.getParameter("chainSoloLeft");
    ASSERT_NE(solo, nullptr);
    ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Reference));
    solo->setValueNotifyingHost(1.0f);
    rig.play(0.25, 0.1f);
    solo->setValueNotifyingHost(0.0f);
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "changed");
    EXPECT_FALSE(rig.proc.getMatchReference().has_value());
  }
  {
    // The chain's side of it: anything the chain state reports. Here the
    // input routing, mid-window.
    MatchRig rig;
    ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Reference));
    rig.play(1.0, 0.1f);
    rig.proc.setInputMode(TONE3000Processor::InputMode::Left);
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "changed");
    rig.play(4.5, 0.1f);
    EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle") << "the window was cancelled";
    EXPECT_FALSE(rig.proc.getMatchReference().has_value());
  }
  {
    // A knob that had only just come to rest when the measurement was armed
    // is not a change under it (its revision bump is still on its way).
    MatchRig rig;
    setOutputDb(rig.proc, -3.0f);
    rig.play(0.25, 0.1f);
    EXPECT_EQ(field(rig.measure(Measure::Reference, 0.1f), "state"), "done");
  }
}

// A rig that is not whole is not measured: a model still loading plays dry
// until it lands. And an offline render moves no parameters: not armed, and
// a window caught by one is dropped.
TEST(LoudnessMatchProcessorTest, AMeasurementWaitsForAWholeRigAndARealtimeHost) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  restoreOneBlockRig(proc, makeNamBlockTree("amp", 1, 100));
  EXPECT_FALSE(proc.startMatchMeasure(Measure::Reference)) << "the amp is still loading";
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_TRUE(proc.startMatchMeasure(Measure::Reference));
  proc.cancelMatchMeasure();

  proc.setNonRealtime(true);
  EXPECT_FALSE(proc.startMatchMeasure(Measure::Reference)) << "a bounce sets nothing";
  proc.setNonRealtime(false);

  MatchRig rig;
  ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Reference));
  rig.play(4.5, 0.1f);
  rig.proc.setNonRealtime(true);
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "changed");
  EXPECT_FALSE(rig.proc.getMatchReference().has_value());

  // A fast bounce can start and finish before the next editor poll.
  rig.proc.setNonRealtime(false);
  ASSERT_TRUE(rig.proc.startMatchMeasure(Measure::Reference));
  rig.proc.setNonRealtime(true);
  rig.play(4.5, 0.1f);
  rig.proc.setNonRealtime(false);
  EXPECT_EQ(field(rig.proc.pollMatchMeasure(), "state"), "idle");
  EXPECT_FALSE(rig.proc.getMatchReference().has_value());
}

// The trim is part of the output stage's one smoothed gain: switching it on
// at +12 dB glides there (a step would jump 0.3 at a crest) and off again.
TEST(LoudnessMatchProcessorTest, ATrimChangeGlides) {
  MatchRig rig;
  const float amplitude = 0.1f, gain = gainOf(12.0);
  const auto before = rig.play(0.25, amplitude);

  setMatchEnabled(rig.proc, true);
  setDenormalised(rig.proc, "matchTrim", 12.0f);
  const auto rise = rig.play(0.25, amplitude);
  EXPECT_LT(steepestStep(rise, before.back()), toneSlope(amplitude * gain) * 1.1f);
  EXPECT_NEAR(peakOf(std::vector<float>(rise.end() - kBlock, rise.end())), amplitude * gain, 0.002f);

  setMatchEnabled(rig.proc, false);
  const auto fall = rig.play(0.25, amplitude);
  EXPECT_LT(steepestStep(fall, rise.back()), toneSlope(amplitude * gain) * 1.1f);
  EXPECT_NEAR(peakOf(std::vector<float>(fall.end() - kBlock, fall.end())), amplitude, 0.001f);
}

// The transition that separate smoothers get wrong. Rig A: Output -24 dB,
// the trim +24 dB. Rig B: both at 0 dB. Each is unity, so going from one to
// the other must be too. Two gains gliding at their own rates would be
// 20 dB over on the way there and 7 dB under on the way back. A host
// recalling both parameters lands them in one callback, as here.
TEST(LoudnessMatchProcessorTest, TradingOutputForTrimStaysAtUnity) {
  MatchRig rig;
  const float amplitude = 0.2f;
  const auto setRig = [&](bool a) {
    setOutputDb(rig.proc, a ? -24.0f : 0.0f);
    setDenormalised(rig.proc, "matchTrim", a ? 24.0f : 0.0f);
  };
  setMatchEnabled(rig.proc, true);
  setRig(true);
  rig.play(0.5, amplitude);
  ASSERT_NEAR(peakOf(rig.play(0.25, amplitude)), amplitude, 0.005f) << "rig A is unity";

  for (const bool a : {false, true, false, true}) {
    SCOPED_TRACE(a ? "to rig A" : "to rig B");
    setRig(a);
    const auto through = rig.play(0.25, amplitude);
    EXPECT_LE(peakOf(through), amplitude * 1.02f) << "overshoot on the way";
    EXPECT_GE(quietestCycle(through), amplitude * 0.98f) << "dip on the way";
  }
}

// The same pair through the two splices that set parameters one after the
// other with the audio running: a preset switch and a project restore. Both
// mute, set, and come back up; the output must come back at unity, not on a
// gain still travelling from the other rig's (or from a half-set pair).
TEST(LoudnessMatchProcessorTest, APresetOrStateSpliceThatTradesOutputForTrimNeverOvershoots) {
  TempDir tmp;
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  setMatchEnabled(proc, true);

  setOutputDb(proc, -24.0f);
  setDenormalised(proc, "matchTrim", 24.0f);
  const juce::String a = proc.savePreset("Output down, trim up")["id"].toString();
  juce::MemoryBlock stateA;
  proc.getStateInformation(stateA);

  setOutputDb(proc, 0.0f);
  setDenormalised(proc, "matchTrim", 0.0f);
  const juce::String b = proc.savePreset("Flat")["id"].toString();
  juce::MemoryBlock stateB;
  proc.getStateInformation(stateB);
  ASSERT_TRUE(a.isNotEmpty() && b.isNotEmpty());

  LiveAudio audio(proc);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const size_t from = audio.blockCount();
  ASSERT_GT(from, 0u);

  for (int round = 0; round < 4; ++round) {
    ASSERT_TRUE(proc.loadPreset(a));
    pumpMessages(120);
    ASSERT_TRUE(proc.loadPreset(b));
    pumpMessages(120);
  }
  for (int round = 0; round < 3; ++round) {
    proc.setStateInformation(stateA.getData(), static_cast<int>(stateA.getSize()));
    pumpMessages(150);
    proc.setStateInformation(stateB.getData(), static_cast<int>(stateB.getSize()));
    pumpMessages(150);
  }
  ASSERT_TRUE(pumpUntil([&] { return !proc.isChainEditFadeHeld(); }));
  pumpMessages(300);

  const auto peaks = audio.peaksFrom(from);
  ASSERT_FALSE(peaks.empty());
  EXPECT_LE(*std::max_element(peaks.begin(), peaks.end()), LiveAudio::kAmplitude * 1.03f)
      << "a splice came back up over unity";
  EXPECT_NEAR(peaks.back(), LiveAudio::kAmplitude, 0.01f) << "and the rig ends at unity";
  EXPECT_LT(*std::min_element(peaks.begin(), peaks.end()), LiveAudio::kAmplitude * 0.5f)
      << "the splices were muted, so they were heard at all by this test";
}

// The clip LED is the player's standing protection once a trim is set, so
// the output meter has to read what leaves the plugin.
TEST(LoudnessMatchProcessorTest, TheOutputMeterReadsTheTrimmedLevel) {
  MatchRig rig;
  const auto meterDb = [&] {
    return static_cast<double>(rig.proc.getMeterLevels()["output"][0]);
  };
  rig.play(0.5, 0.1f);
  const double before = meterDb();
  EXPECT_NEAR(before, -20.0, 0.2);

  setMatchEnabled(rig.proc, true);
  setDenormalised(rig.proc, "matchTrim", 6.0f);
  rig.play(0.5, 0.1f);
  EXPECT_NEAR(meterDb() - before, 6.0, 0.2);
}

TEST(LoudnessMatchProcessorTest, MatchSurvivesStateRoundTrip) {
  juce::MemoryBlock state;
  {
    TONE3000Processor a;
    EXPECT_EQ(static_cast<int>(stateTreeOf(a).getProperty("schemaVersion")), 1);
    setMatchEnabled(a, true);
    setDenormalised(a, "matchTrim", -4.5f);
    EXPECT_EQ(static_cast<int>(stateTreeOf(a).getProperty("schemaVersion")), 2);
    a.setMatchReference(-16.5, false);
    a.getStateInformation(state);
  }
  TONE3000Processor b;
  b.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  EXPECT_TRUE(matchEnabled(b));
  EXPECT_NEAR(denormalised(b, "matchTrim"), -4.5f, 0.01f);
  ASSERT_TRUE(b.getMatchReference().has_value());
  EXPECT_NEAR(*b.getMatchReference(), -16.5, 1e-9);
}

TEST(LoudnessMatchProcessorTest, StateFromBeforeLoudnessMatchLandsOffAtUnity) {
  // A session saved by a build without the feature carries neither
  // parameter and no reference. Restoring it must play as it always did:
  // off, 0 dB, whatever this instance held before. The reference is the
  // player's (the machine-wide one), so it stays.
  juce::ValueTree tree;
  {
    TONE3000Processor old;
    old.parameters.getParameter("gateThreshold")->setValueNotifyingHost(0.6f);
    tree = stateTreeOf(old);
  }
  ASSERT_TRUE(tree.isValid());
  ASSERT_FALSE(tree.hasProperty("matchReference")) << "no reference is written until one is set";
  juce::ValueTree params = tree.getChildWithName("PARAMETERS");
  ASSERT_TRUE(params.isValid());
  for (const auto* id : {"matchEnabled", "matchTrim"}) {
    const auto child = params.getChildWithProperty("id", id);
    ASSERT_TRUE(child.isValid());
    params.removeChild(child, nullptr);
  }

  TONE3000Processor proc;
  setMatchEnabled(proc, true);
  setDenormalised(proc, "matchTrim", 9.0f);
  proc.setMatchReference(-18.0, false);
  restoreStateTree(proc, tree);
  EXPECT_NEAR(proc.parameters.getRawParameterValue("gateThreshold")->load(), -40.0f, 0.01f)
      << "the old state's own parameters must still restore";
  EXPECT_FALSE(matchEnabled(proc));
  EXPECT_FLOAT_EQ(denormalised(proc, "matchTrim"), 0.0f);
  ASSERT_TRUE(proc.getMatchReference().has_value());
  EXPECT_NEAR(*proc.getMatchReference(), -18.0, 1e-9);
}

TEST(LoudnessMatchProcessorTest, PresetsCarryTheTrimButNotTheReference) {
  TempDir tmp;
  TONE3000Processor proc;
  proc.setPresetStoreForTesting(tmp.dir);
  setMatchEnabled(proc, true);
  setDenormalised(proc, "matchTrim", 4.0f);
  proc.setMatchReference(-16.0, false);
  const juce::var matched = proc.savePreset("Matched");
  ASSERT_TRUE(matched.isObject());

  setMatchEnabled(proc, false);
  setDenormalised(proc, "matchTrim", -12.0f);
  proc.setMatchReference(-20.0, false);
  ASSERT_TRUE(proc.loadPreset(matched["id"].toString()));
  EXPECT_TRUE(matchEnabled(proc));
  EXPECT_NEAR(denormalised(proc, "matchTrim"), 4.0f, 0.01f);
  ASSERT_TRUE(proc.getMatchReference().has_value());
  EXPECT_NEAR(*proc.getMatchReference(), -20.0, 1e-9)
      << "the reference is the player's level, not the preset's";

  // New: every preset-managed parameter back to its default.
  ASSERT_TRUE(proc.resetToDefault());
  EXPECT_FALSE(matchEnabled(proc));
  EXPECT_FLOAT_EQ(denormalised(proc, "matchTrim"), 0.0f);
  EXPECT_TRUE(static_cast<bool>(proc.getChainState(-1)["atDefault"]));
  setDenormalised(proc, "matchTrim", 1.0f);
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["atDefault"]));
}

// The reference seeds new instances machine-wide. Both halves over a scratch
// set, as for the calibration and oversampling defaults: the test binary
// never touches the real settings file.
TEST(LoudnessMatchProcessorTest, TheReferenceIsAMachineDefault) {
  juce::PropertySet settings;
  TONE3000Processor a;
  a.setMatchReference(-17.25);
  a.writeMatchReferenceDefault(settings);
  ASSERT_TRUE(settings.containsKey("matchReference"));

  TONE3000Processor b;
  b.applyMachineDefaultParameters(settings);
  ASSERT_TRUE(b.getMatchReference().has_value());
  EXPECT_NEAR(*b.getMatchReference(), -17.25, 1e-9);

  // Cleared, it leaves the file.
  a.setMatchReference(std::nullopt);
  EXPECT_FALSE(a.getMatchReference().has_value());
  a.writeMatchReferenceDefault(settings);
  EXPECT_FALSE(settings.containsKey("matchReference"));
}

// The settings file is text, and a project can be edited. A stored value is
// a reference only when it is nothing but a level in range. A lenient parse
// reads "" as 0 LUFS and "-18oops" as -18, and every later match would
// chase a level nobody measured.
TEST(LoudnessMatchProcessorTest, AStoredReferenceThatIsNotALevelIsIgnored) {
  TONE3000Processor proc;
  proc.setMatchReference(-20.0, false);
  for (const char* junk : {"", "   ", "-18oops", "oops", "--5", "1.2.3", "-", ".", "nan", "inf",
                           "1e2", "500", "-71"}) {
    SCOPED_TRACE(std::string("stored \"") + junk + "\"");
    juce::PropertySet settings;
    settings.setValue("matchReference", junk);
    proc.applyMachineDefaultParameters(settings);
    ASSERT_TRUE(proc.getMatchReference().has_value());
    EXPECT_NEAR(*proc.getMatchReference(), -20.0, 1e-9);

    juce::ValueTree tree = stateTreeOf(proc);
    ASSERT_TRUE(tree.isValid());
    tree.setProperty("matchReference", junk, nullptr);
    restoreStateTree(proc, tree);
    ASSERT_TRUE(proc.getMatchReference().has_value());
    EXPECT_NEAR(*proc.getMatchReference(), -20.0, 1e-9);
  }

  // What a level looks like: a sign, digits, a point, room around it.
  const std::vector<std::pair<const char*, double>> levels = {
      {" -18.5 ", -18.5}, {"-23", -23.0}, {"+3", 3.0}, {"-.5", -0.5}, {"-18.", -18.0}};
  for (const auto& [text, level] : levels) {
    SCOPED_TRACE(std::string("stored \"") + text + "\"");
    juce::PropertySet settings;
    settings.setValue("matchReference", text);
    proc.applyMachineDefaultParameters(settings);
    ASSERT_TRUE(proc.getMatchReference().has_value());
    EXPECT_NEAR(*proc.getMatchReference(), level, 1e-9);
  }
}

// A/B compare.

namespace {

std::string compareSlot(TONE3000Processor& proc) {
  return field(proc.getChainState(-1), "compareSlot");
}

int toneCount(TONE3000Processor& proc) {
  const LaneIds lane = laneOf(proc.getChainState(-1), "chain");
  return static_cast<int>(std::count_if(lane.begin(), lane.end(),
                                        [](const std::string& id) { return id != "+"; }));
}

}  // namespace

// Two rigs, each with its own chain and its own trim: the flip brings both
// back, which is what makes a matched A/B an equal-level one.
TEST(CompareSlotTest, EachSlotKeepsItsRigAndItsTrim) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  restoreOneBlockRig(proc, makeIrBlockTree("cab", 1, 100));
  ASSERT_TRUE(waitForChainLoaded(proc));
  setMatchEnabled(proc, true);
  setDenormalised(proc, "matchTrim", 3.0f);
  EXPECT_EQ(compareSlot(proc), "a");

  // The first toggle: B starts as A, so nothing moves.
  proc.toggleCompareSlot();
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_EQ(toneCount(proc), 1);
  EXPECT_NEAR(denormalised(proc, "matchTrim"), 3.0f, 0.01f);

  // B becomes its own rig.
  ASSERT_TRUE(proc.removeChainBlock("cab"));
  setDenormalised(proc, "matchTrim", -6.0f);
  ASSERT_EQ(toneCount(proc), 0);

  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(compareSlot(proc), "a");
  EXPECT_EQ(toneCount(proc), 1) << "rig A's cab is back, loaded from the slot's own bytes";
  EXPECT_NEAR(denormalised(proc, "matchTrim"), 3.0f, 0.01f);
  EXPECT_TRUE(matchEnabled(proc));

  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_EQ(toneCount(proc), 0);
  EXPECT_NEAR(denormalised(proc, "matchTrim"), -6.0f, 0.01f);

  // Flipping untouched rigs back and forth keeps both.
  for (int round = 0; round < 2; ++round) {
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(compareSlot(proc), "a");
    EXPECT_EQ(toneCount(proc), 1);
    EXPECT_NEAR(denormalised(proc, "matchTrim"), 3.0f, 0.01f);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(compareSlot(proc), "b");
    EXPECT_EQ(toneCount(proc), 0);
    EXPECT_NEAR(denormalised(proc, "matchTrim"), -6.0f, 0.01f);
  }

  // Edits made in a slot are what it holds the next time round.
  setDenormalised(proc, "matchTrim", -2.0f);
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_NEAR(denormalised(proc, "matchTrim"), -2.0f, 0.01f);
}

TEST(CompareSlotTest, ChainUndoAndRedoFollowTheLiveRig) {
  MatchRig rig;
  auto& proc = rig.proc;
  restoreOneBlockRig(proc, makeIrBlockTree("cab", 1, 100));
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.setStereoMode(true);  // A's last edit before copying it.
  proc.toggleCompareSlot();
  EXPECT_FALSE(proc.undoChain());
  ASSERT_TRUE(proc.removeChainBlock("cab"));
  proc.setStereoMode(false);  // B's last edit leaves the cab removed.
  setDenormalised(proc, "matchTrim", -6.0f);
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(compareSlot(proc), "b");
  ASSERT_TRUE(proc.undoChain());
  EXPECT_TRUE(proc.isStereoMode());
  EXPECT_EQ(toneCount(proc), 0);
  EXPECT_NEAR(denormalised(proc, "matchTrim"), -6.0f, 0.01f);

  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(compareSlot(proc), "a");
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.isStereoMode());
  EXPECT_EQ(toneCount(proc), 1);
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_EQ(compareSlot(proc), "b");
  ASSERT_TRUE(proc.redoChain());
  EXPECT_FALSE(proc.isStereoMode());
  EXPECT_EQ(toneCount(proc), 0);
}

TEST(CompareSlotTest, BothRigsFollowThePlayersInputChoice) {
  MatchRig rig;
  auto& proc = rig.proc;
  using Input = TONE3000Processor::InputMode;
  proc.toggleCompareSlot();
  for (const auto feed : {Input::Left, Input::Right, Input::DualMono, Input::Stereo}) {
    proc.setInputMode(feed);
    const auto before = compareSlot(proc);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    ASSERT_NE(compareSlot(proc), before);
    EXPECT_EQ(proc.getInputMode(), feed);
  }
}

TEST(CompareSlotTest, BranchedRigDoesNotChangeTheOtherRigsStereoFeed) {
  MatchRig rig;
  auto& proc = rig.proc;
  seedStereoChains(proc, {"cab"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.setChainBranch("left", "cab"));
  proc.toggleCompareSlot();
  ASSERT_TRUE(proc.clearChainBranch());
  using Input = TONE3000Processor::InputMode;
  for (const auto feed : {Input::Stereo, Input::DualMono}) {
    proc.setInputMode(feed);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(proc.getInputMode(), Input::Left);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(proc.getInputMode(), feed);
  }

  // An explicit choice on the branched rig supersedes its forced Left.
  for (const auto jack : {Input::Left, Input::Right}) {
    proc.setInputMode(Input::Stereo);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    ASSERT_EQ(proc.getInputMode(), Input::Left);
    proc.setInputMode(jack);
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
    EXPECT_EQ(proc.getInputMode(), jack);
  }

  proc.setInputMode(Input::Stereo);
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  ASSERT_TRUE(proc.clearChainBranch());
  proc.toggleCompareSlot();
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(proc.getInputMode(), Input::Stereo);
}

// Both slots can show the same preset. A rename or a delete reaches the
// parked one too, so a flip never brings back a name that is gone.
TEST(CompareSlotTest, TheParkedSlotFollowsARenameAndADelete) {
  const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-compare-" + juce::Uuid().toString());
  ASSERT_TRUE(dir.createDirectory().wasOk());
  const juce::ScopeGuard cleanup{[&] { dir.deleteRecursively(); }};
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(dir);
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  restoreOneBlockRig(proc, makeIrBlockTree("cab", 1, 100));
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto id = proc.savePreset("Clean")["id"].toString();
  ASSERT_TRUE(id.isNotEmpty());
  const auto shown = [&] {
    const auto preset = proc.getChainState(-1)["preset"];
    return std::pair{preset["id"].toString(), preset["name"].toString()};
  };
  const auto flip = [&] {
    proc.toggleCompareSlot();
    ASSERT_TRUE(waitForChainLoaded(proc));
  };
  flip();
  ASSERT_EQ(shown().second, "Clean");

  ASSERT_TRUE(proc.renamePreset(id, "Clean 2"));
  flip();
  EXPECT_EQ(compareSlot(proc), "a");
  EXPECT_EQ(shown().first, id);
  EXPECT_EQ(shown().second, "Clean 2");

  flip();
  ASSERT_TRUE(proc.removeChainBlock("cab"));
  LiveAudio audio(proc);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  proc.toggleCompareSlot();
  ASSERT_TRUE(static_cast<bool>(proc.getChainState(-1)["comparePending"]));
  ASSERT_TRUE(proc.deletePreset(id));
  ASSERT_TRUE(pumpUntil([&] {
    return toneCount(proc) == 1 && !static_cast<bool>(proc.getChainState(-1)["comparePending"]);
  }));
  EXPECT_TRUE(shown().first.isEmpty());
  EXPECT_TRUE(shown().second.isEmpty());
}

// With the rig playing, the other rig's engines are built first and the
// current one keeps sounding. The slot shown is where the rig is heading,
// and a poll by revision sees it (the UI's way to offer the flip back).
// Flipping back before the switch lands stands it down: the rig that never
// stopped playing stays.
TEST(CompareSlotTest, ALiveFlipIsStagedAndAFlipBackStandsItDown) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  restoreOneBlockRig(proc, makeNamBlockTree("amp", 1, 100));
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.toggleCompareSlot();
  ASSERT_TRUE(proc.removeChainBlock("amp"));  // rig B: no amp
  ASSERT_EQ(compareSlot(proc), "b");
  ASSERT_EQ(toneCount(proc), 0);

  LiveAudio audio(proc);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  const int known = static_cast<int>(proc.getChainState(-1)["revision"]);
  proc.toggleCompareSlot();
  const juce::var heading = proc.getChainState(known);
  EXPECT_FALSE(static_cast<bool>(heading["unchanged"])) << "the pending flip bumps the revision";
  EXPECT_EQ(field(heading, "compareSlot"), "a") << "the slot shown is where the rig is heading";
  EXPECT_TRUE(static_cast<bool>(heading["comparePending"]));
  EXPECT_EQ(toneCount(proc), 0) << "rig B keeps playing while rig A's amp builds";
  EXPECT_FALSE(proc.startMatchMeasure(Measure::Reference))
      << "the rig about to be heard is not the one playing";

  proc.toggleCompareSlot();
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["comparePending"]));
  pumpMessages(600);  // the stood-down build would hand over in here
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_EQ(toneCount(proc), 0);

  proc.toggleCompareSlot();
  ASSERT_TRUE(pumpUntil([&] {
    return compareSlot(proc) == "a" && toneCount(proc) == 1 && !proc.isChainEditFadeHeld() &&
           waitForChainLoaded(proc, 1);
  })) << "the staged flip to rig A did not complete";
  EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["comparePending"]));
}

TEST(CompareSlotTest, AProjectRestoreDropsTheSlots) {
  ChainTestProcessor proc;
  proc.setStereoMode(true);
  proc.toggleCompareSlot();
  setDenormalised(proc, "matchTrim", 5.0f);
  ASSERT_EQ(compareSlot(proc), "b");

  juce::MemoryBlock state;
  proc.getStateInformation(state);
  proc.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  EXPECT_EQ(compareSlot(proc), "a") << "the restored rig is rig A, alone";
  EXPECT_NEAR(denormalised(proc, "matchTrim"), 5.0f, 0.01f);

  // The old rig A is gone with the session: the next toggle starts over.
  proc.toggleCompareSlot();
  EXPECT_EQ(compareSlot(proc), "b");
  EXPECT_FALSE(proc.undoChain());
  EXPECT_NEAR(denormalised(proc, "matchTrim"), 5.0f, 0.01f);
}
