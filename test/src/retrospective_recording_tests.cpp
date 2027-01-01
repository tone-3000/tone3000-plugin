#include "chain_test_helpers.h"

#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

namespace {
struct TakeDirectory {
  juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-take-test-" + juce::Uuid().toString());
  ~TakeDirectory() { dir.deleteRecursively(); }
};

struct Transport : juce::AudioPlayHead {
  juce::Optional<PositionInfo> getPosition() const override {
    PositionInfo info;
    info.setBpm(123.5);
    return info;
  }
};

void passThrough(ChainTestProcessor& proc, juce::AudioBuffer<float>& block) {
  t3k::RetrospectiveRecorder::Block tap(proc.recorder, block, proc);
}

void checkWave(const juce::File& file, int rate, const juce::AudioBuffer<float>& expected, int skip = 0) {
  juce::WavAudioFormat format;
  auto stream = file.createInputStream();
  ASSERT_NE(stream, nullptr);
  std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(stream.release(), true));
  ASSERT_NE(reader, nullptr);
  EXPECT_EQ(reader->sampleRate, rate);
  EXPECT_TRUE(reader->usesFloatingPointData);
  EXPECT_EQ(reader->bitsPerSample, 32u);
  const int count = expected.getNumSamples() - skip;
  ASSERT_EQ(reader->lengthInSamples, count);
  ASSERT_EQ(reader->numChannels, static_cast<unsigned>(expected.getNumChannels()));
  juce::AudioBuffer<float> actual(expected.getNumChannels(), count);
  ASSERT_TRUE(reader->read(&actual, 0, count, 0, true, true));
  for (int c = 0; c < actual.getNumChannels(); ++c)
    EXPECT_TRUE(std::equal(actual.getReadPointer(c), actual.getReadPointer(c) + count,
                           expected.getReadPointer(c, skip))) << file.getFileName().toStdString() << " channel " << c;
}

TEST(RetrospectiveRecording, SavesActualHostOutputAndUntrimmedInputWithoutPaddingOrClipping) {
  struct Format { int rate, channels, block; };
  for (const auto config : {Format{44100, 1, 113}, Format{48000, 2, 127}, Format{96000, 2, 512}}) {
    const auto [rate, channels, block] = config;
    SCOPED_TRACE(rate);
    Transport transport;
    ChainTestProcessor proc;
    proc.setPlayConfigDetails(channels, channels, rate, block);
    proc.setPlayHead(&transport);
    proc.setStereoMode(channels == 2);
    auto* gain = proc.parameters.getParameter("inputLevel");
    // inputLevel is itself normalised. The processor maps 0..1 to ±24 dB.
    gain->setValueNotifyingHost(0.375f);
    proc.prepareToPlay(rate, block);
    EXPECT_FALSE(proc.recorder.recording());
    ASSERT_TRUE(proc.recorder.start(15).wasOk());
    juce::AudioBuffer<float> dry(channels, block);
    for (int c = 0; c < channels; ++c) {
      auto input = makeNoise(block, 91 + c, 1.5f);
      dry.copyFrom(c, 0, input.data(), block);
    }
    auto wet = dry;
    juce::MidiBuffer midi;
    proc.processBlock(wet, midi);
    ASSERT_FALSE(std::equal(dry.getReadPointer(0), dry.getReadPointer(0) + block, wet.getReadPointer(0)));
    EXPECT_GT(proc.recorder.milliseconds(), 0);
    auto take = proc.freezeRecording();
    ASSERT_NE(take, nullptr);
    const int latency = proc.getLatencySamples();
    EXPECT_FALSE(proc.recorder.recording());
    proc.setPlayHead(nullptr);
    gain->setValueNotifyingHost(0.5625f);
    proc.releaseResources();
    TakeDirectory exported;
    ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
    checkWave(exported.dir.getChildFile("DI.wav"), rate, dry);
    checkWave(exported.dir.getChildFile("Processed.wav"), rate, wet);
    const auto meta = juce::JSON::parse(exported.dir.getChildFile("Take.json"));
    EXPECT_EQ(static_cast<int>(meta["frames"]), block);
    EXPECT_TRUE(meta.hasProperty("latencySamplesAtSave"));
    EXPECT_EQ(static_cast<int>(meta["latencySamplesAtSave"]), latency);
    EXPECT_DOUBLE_EQ(static_cast<double>(meta["bpmAtEnd"]), 123.5);
    const auto preset = t3k::presetfile::read(exported.dir.getChildFile(meta["presetAtSave"].toString()));
    ASSERT_TRUE(preset.hasType(PresetManager::kPresetTag));
    const auto level = preset.getChildWithName("Params").getChildWithProperty("id", "inputLevel");
    ASSERT_TRUE(level.isValid());
    EXPECT_NEAR(static_cast<double>(level["value"]), 0.375, 0.001);
    EXPECT_EQ(static_cast<bool>(preset.getChildWithName("ChainSnapshot")["stereoEnabled"]), channels == 2);
  }
}

TEST(RetrospectiveRecording, WrapKeepsLastFramesChronologicallyAcrossOddBlocks) {
  constexpr int rate = 44100, block = 257;
  constexpr int frames = 15 * rate + block + 41;
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, rate, block);
  proc.setInputMode(TONE3000Processor::InputMode::Right);
  proc.prepareToPlay(rate, block);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  juce::AudioBuffer<float> dry(2, frames), wet(2, frames);
  auto input = makeNoise(frames, 972);
  for (int c = 0; c < 2; ++c) dry.copyFrom(c, 0, input.data(), frames);
  wet.clear();
  wet.copyFrom(1, 0, dry, 1, 0, frames);
  juce::MidiBuffer midi;
  constexpr int beforeFull = 15 * rate - 1;
  for (int offset = 0; offset < frames;) {
    const int boundary = offset < beforeFull ? beforeFull : frames;
    const int length = std::min(boundary - offset, block);
    juce::AudioBuffer<float> slice(wet.getArrayOfWritePointers(), 2, offset, length);
    proc.processBlock(slice, midi);
    offset += length;
    if (offset == beforeFull) EXPECT_EQ(proc.recorder.milliseconds(), 14999);
  }
  ASSERT_EQ(proc.recorder.milliseconds(), 15000);
  EXPECT_FALSE(proc.recorder.complete());
  EXPECT_EQ(proc.recorder.transport().bar, 0);
  EXPECT_EQ(proc.recorder.transport().beat, 0);
  auto take = proc.freezeRecording();
  ASSERT_NE(take, nullptr);
  TakeDirectory exported;
  ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
  checkWave(exported.dir.getChildFile("DI.wav"), rate, dry, frames - 15 * rate);
  checkWave(exported.dir.getChildFile("Processed.wav"), rate, wet, frames - 15 * rate);
  EXPECT_FALSE(juce::JSON::parse(exported.dir.getChildFile("Take.json")).hasProperty("bpmAtEnd"));
}

TEST(RetrospectiveRecording, CaptureLeavesHostAudioLatencyAndSavedStateUnchanged) {
  ChainTestProcessor reference, armed;
  for (auto* proc : {&reference, &armed}) {
    proc->setPlayConfigDetails(2, 2, 44100, 256);
    proc->prepareToPlay(44100, 256);
  }
  juce::MemoryBlock before, after;
  armed.getStateInformation(before);
  ASSERT_TRUE(armed.recorder.start(15).wasOk());
  const auto signal = makeNoise(4096, 215);
  const auto normal = processStereo(reference, signal, 256);
  const auto captured = processStereo(armed, signal, 256);
  EXPECT_TRUE(normal == captured);
  EXPECT_EQ(reference.getLatencySamples(), armed.getLatencySamples());
  armed.getStateInformation(after);
  EXPECT_TRUE(before == after);
}

TEST(RetrospectiveRecording, BlockLongerThanWindowAndChangedChannelCountKeepOnlyTheValidTail) {
  ChainTestProcessor proc;
  constexpr int rate = 8000, frames = 15 * rate + 37;
  proc.recorder.prepare(rate);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  juce::AudioBuffer<float> stereo(2, 19);
  stereo.clear();
  passThrough(proc, stereo);
  juce::AudioBuffer<float> dry(1, frames);
  const auto input = makeNoise(frames, 209);
  dry.copyFrom(0, 0, input.data(), frames);
  auto wet = dry;
  {
    t3k::RetrospectiveRecorder::Block tap(proc.recorder, wet, proc);
    wet.applyGain(0.25f);
  }
  auto take = proc.freezeRecording();
  ASSERT_NE(take, nullptr);
  TakeDirectory exported;
  ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
  checkWave(exported.dir.getChildFile("DI.wav"), rate, dry, 37);
  checkWave(exported.dir.getChildFile("Processed.wav"), rate, wet, 37);
}

TEST(RetrospectiveRecording, PortablePresetIsDetachedAndRetryNeverOverwritesAnExistingTake) {
  TakeDirectory exported;
  std::unique_ptr<t3k::RetrospectiveRecorder::Take> take;
  {
    ChainTestProcessor proc;
    proc.setPlayConfigDetails(2, 2, kFs, 256);
    proc.prepareToPlay(kFs, 256);
    seedStereoChains(proc, {"cabinet"}, {});
    ASSERT_TRUE(waitForChainLoaded(proc));
    ASSERT_TRUE(proc.recorder.start(15).wasOk());
    processStereo(proc, makeNoise(512, 414), 256);
    take = proc.freezeRecording();
  }
  ASSERT_NE(take, nullptr);
  ASSERT_TRUE(exported.dir.createDirectory().wasOk());
  auto sentinel = exported.dir.getChildFile("DI.wav");
  ASSERT_TRUE(sentinel.replaceWithText("existing"));
  EXPECT_TRUE(take->writeFolder(exported.dir).failed());
  EXPECT_EQ(sentinel.loadFileAsString(), "existing");
  const auto retry = exported.dir.getChildFile("Retry");
  EXPECT_TRUE(take->writeFolder(retry.getChildFile("Missing parent")).failed());
  ASSERT_TRUE(take->writeFolder(retry).wasOk());
  const auto file = retry.getChildFile("At save.t3kpreset");
  PresetManager store(exported.dir.getChildFile("imported"));
  ASSERT_TRUE(store.importPresets(file).wasOk());
  const auto list = store.list();
  ASSERT_EQ(list.size(), 1u);
  const auto chain = store.load(list.front().id).getChildWithName("ChainSnapshot");
  const auto block = chain.getChildWithName("ChainBlocks").getChildWithProperty("id", "cabinet");
  const auto bytes = block.getChildWithName("ModelCache").getChild(0).getProperty("data");
  ASSERT_NE(bytes.getBinaryData(), nullptr);
  juce::MemoryBlock expected;
  ASSERT_TRUE(testFile("cab-ir-test.wav").loadFileAsData(expected));
  EXPECT_TRUE(*bytes.getBinaryData() == expected);
  const auto archive = exported.dir.getChildFile("take.zip");
  ASSERT_TRUE(take->writeZip(archive).wasOk());
  EXPECT_TRUE(take->writeZip(archive).failed());
  const juce::ZipFile zip(archive);
  EXPECT_EQ(zip.getNumEntries(), 4);
  for (const auto* name : {"DI.wav", "Processed.wav", "At save.t3kpreset", "Take.json"})
    EXPECT_GE(zip.getIndexOfFileName(name), 0);

  // The Files picker must be able to keep the ZIP past the export job.
  const auto source = exported.dir.getChildFile("Files.zip");
  auto document = std::make_shared<juce::TemporaryFile>(source, source);
  {
    t3k::RetrospectiveRecorder recorder;
    auto saving = recorder.exportTake(std::move(take), {}, document);
    ASSERT_TRUE(saving.valid());
    const auto [target, result] = saving.get();
    ASSERT_TRUE(result.wasOk());
    EXPECT_EQ(target, source);
  }
  EXPECT_EQ(juce::ZipFile(source).getNumEntries(), 4);
  document.reset();
  EXPECT_FALSE(source.exists());
}

TEST(RetrospectiveRecording, ExportCanRetryAndProcessorTeardownDrainsTheWriter) {
  TakeDirectory exported;
  ASSERT_TRUE(exported.dir.createDirectory().wasOk());
  std::future<t3k::RetrospectiveRecorder::Export> saving;
  juce::AudioBuffer<float> dry(2, 256);
  for (int c = 0; c < 2; ++c) {
    const auto input = makeNoise(256, 91 + c);
    dry.copyFrom(c, 0, input.data(), 256);
  }
  auto wet = dry;
  {
    ChainTestProcessor proc;
    proc.setPlayConfigDetails(2, 2, kFs, 256);
    proc.setStereoMode(true);
    proc.prepareToPlay(kFs, 256);
    ASSERT_TRUE(proc.recorder.start(15).wasOk());
    juce::MidiBuffer midi;
    proc.processBlock(wet, midi);
    std::shared_ptr<const t3k::RetrospectiveRecorder::Take> take = proc.freezeRecording();
    ASSERT_NE(take, nullptr);
    auto failed = proc.recorder.exportTake(take, exported.dir.getChildFile("No parent"));
    ASSERT_TRUE(failed.valid());
    EXPECT_TRUE(failed.get().second.failed());
    saving = proc.recorder.exportTake(std::move(take), exported.dir);
    ASSERT_TRUE(saving.valid());
  }
  ASSERT_EQ(saving.wait_for(std::chrono::seconds(0)), std::future_status::ready);
  const auto [folder, result] = saving.get();
  ASSERT_TRUE(result.wasOk()) << result.getErrorMessage().toStdString();
  checkWave(folder.getChildFile("DI.wav"), static_cast<int>(kFs), dry);
  checkWave(folder.getChildFile("Processed.wav"), static_cast<int>(kFs), wet);
}

TEST(RetrospectiveRecording, PausingKeepsHistoryUnlessTheSampleRateChanges) {
  ChainTestProcessor proc;
  EXPECT_TRUE(proc.recorder.start(60).failed());
  proc.setPlayConfigDetails(2, 2, kFs, 64);
  proc.prepareToPlay(kFs, 64);
  auto signal = makeNoise(512, 17, 0.2f);
  processStereo(proc, signal, 64);
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  EXPECT_TRUE(proc.recorder.start(30).failed());
  proc.setNonRealtime(true);
  processStereo(proc, signal, 64);
  EXPECT_EQ(proc.recorder.milliseconds(), 0);
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  proc.setNonRealtime(false);
  processStereo(proc, signal, 64);
  const int elapsed = proc.recorder.milliseconds();
  EXPECT_GT(elapsed, 0);
  proc.releaseResources();
  proc.prepareToPlay(kFs, 128);
  EXPECT_TRUE(proc.recorder.recording());
  EXPECT_EQ(proc.recorder.milliseconds(), elapsed);
  processStereo(proc, signal, 128);
  EXPECT_GT(proc.recorder.milliseconds(), elapsed);
  proc.recorder.stop();
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  processStereo(proc, signal, 64);
  proc.prepareToPlay(96000, 64);
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  ASSERT_TRUE(proc.recorder.start(15).wasOk());
  proc.releaseResources();
  EXPECT_TRUE(proc.recorder.recording());
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  EXPECT_TRUE(proc.recorder.start(15).failed());
}

TEST(RetrospectiveRecording, ConcurrentFreezeAlwaysReturnsCompletedBlocks) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 128);
  proc.prepareToPlay(kFs, 128);
  std::atomic<bool> stop{false};
  std::thread render([&] {
    juce::AudioBuffer<float> audio(2, 128);
    juce::MidiBuffer midi;
    while (!stop.load()) {
      audio.clear();
      audio.setSample(0, 0, 0.125f);
      proc.processBlock(audio, midi);
    }
  });
  const juce::ScopeGuard finish{[&] {
    stop.store(true);
    render.join();
  }};
  for (int i = 0; i < 8; ++i) {
    ASSERT_TRUE(proc.recorder.start(15).wasOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!proc.recorder.milliseconds() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    auto take = proc.freezeRecording();
    ASSERT_NE(take, nullptr);
    TakeDirectory exported;
    ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
    const auto meta = juce::JSON::parse(exported.dir.getChildFile("Take.json"));
    const int frames = meta["frames"];
    EXPECT_GT(frames, 0);
    EXPECT_EQ(frames % 128, 0);
  }
}

TEST(RetrospectiveRecording, RejectsInvalidAndOversizedBuffersBeforeAllocation) {
  t3k::RetrospectiveRecorder recorder;
  for (double rate : {0.0, -1.0, 48000.5, 1e99, std::numeric_limits<double>::quiet_NaN()}) {
    recorder.prepare(rate);
    EXPECT_TRUE(recorder.start(15).failed());
    EXPECT_TRUE(recorder.startBars(1, 120, 4, 4, 0, false).failed());
  }
  recorder.prepare(192000);
  for (int duration : {0, 14, 120, 181, std::numeric_limits<int>::max()})
    EXPECT_TRUE(recorder.start(duration).failed());
  EXPECT_FALSE(recorder.recording());
}

TEST(RetrospectiveRecording, FractionalTempoKeepsBothTracksOnTheDownbeatAndClickOutOfTheFiles) {
  constexpr double bpm = 271.25;
  constexpr int bars = 3, beats = 7, countIn = 2;
  struct Format { int rate, channels, block; };
  for (const auto [rate, channels, block] :
       {Format{44100, 1, 113}, Format{48000, 2, 257}, Format{96000, 2, 512}}) {
    SCOPED_TRACE(rate);
    const auto boundary = [samplesPerBeat = rate * 30.0 / bpm](int eighths) {
      return static_cast<int>(std::round(samplesPerBeat * eighths));
    };
    const int lead = boundary(countIn * beats), frames = boundary(bars * beats);
    const int total = lead + frames + block + 17;
    Transport transport;
    ChainTestProcessor proc, reference;
    for (auto* p : {&proc, &reference}) {
      p->setPlayConfigDetails(channels, channels, rate, block);
      p->setInputMode(TONE3000Processor::InputMode::Right);
      p->parameters.getParameter("inputLevel")->setValueNotifyingHost(0.375f);
      p->prepareToPlay(rate, block);
    }
    proc.setPlayHead(&transport);
    auto& recorder = proc.recorder;
    ASSERT_TRUE(recorder.startBars(bars, bpm, beats, 8, countIn, true).wasOk());
    const auto initial = recorder.transport();
    EXPECT_EQ(initial.countIn, countIn * beats);
    EXPECT_EQ(initial.bar, 0);
    EXPECT_EQ(initial.beat, 1);
    juce::AudioBuffer<float> plain(channels, total), dry(channels, frames);
    plain.clear();
    const auto signal = makeNoise(total, 501, 0.25f);
    plain.copyFrom(channels - 1, 0, signal.data(), total);
    for (int c = 0; c < channels; ++c) dry.copyFrom(c, 0, signal.data() + lead, frames);
    auto monitor = plain;
    juce::MidiBuffer midi;
    for (int offset = 0; offset < total; offset += block) {
      const int length = std::min(block, total - offset);
      juce::AudioBuffer<float> a(plain.getArrayOfWritePointers(), channels, offset, length);
      juce::AudioBuffer<float> b(monitor.getArrayOfWritePointers(), channels, offset, length);
      reference.processBlock(a, midi);
      proc.processBlock(b, midi);
      ASSERT_EQ(recorder.complete(), offset + length >= lead + frames);
    }
    for (int beat = -countIn * beats; beat < bars * beats; ++beat) {
      const int onset = lead + boundary(beat);
      for (int c = 0; c < channels; ++c) {
        EXPECT_EQ(monitor.getSample(c, onset), plain.getSample(c, onset));
        EXPECT_NE(monitor.getSample(c, onset + 1), plain.getSample(c, onset + 1));
      }
    }
    for (int c = 0; c < channels; ++c)
      EXPECT_TRUE(std::equal(plain.getReadPointer(c, lead + frames), plain.getReadPointer(c) + total,
                             monitor.getReadPointer(c, lead + frames)));
    EXPECT_TRUE(recorder.recording());
    const auto finished = recorder.transport();
    EXPECT_EQ(finished.bar, 0);
    EXPECT_EQ(finished.beat, 0);
    EXPECT_EQ(finished.countIn, 0);
    EXPECT_EQ(recorder.milliseconds(), frames * 1000 / rate);
    EXPECT_TRUE(recorder.start(15).failed());
    recorder.suspend();
    recorder.prepare(88200);
    EXPECT_TRUE(recorder.complete());
    auto take = proc.freezeRecording();
    ASSERT_NE(take, nullptr);
    EXPECT_FALSE(recorder.complete());
    EXPECT_FALSE(recorder.recording());
    TakeDirectory exported;
    ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
    juce::AudioBuffer<float> wet(plain.getArrayOfWritePointers(), channels, lead, frames);
    checkWave(exported.dir.getChildFile("DI.wav"), rate, dry);
    checkWave(exported.dir.getChildFile("Processed.wav"), rate, wet);
    const auto meta = juce::JSON::parse(exported.dir.getChildFile("Take.json"));
    EXPECT_EQ(static_cast<int>(meta["bars"]), bars);
    EXPECT_DOUBLE_EQ(static_cast<double>(meta["bpm"]), bpm);
    EXPECT_DOUBLE_EQ(static_cast<double>(meta["bpmAtEnd"]), 123.5);
    EXPECT_EQ(static_cast<int>(meta["numerator"]), beats);
    EXPECT_EQ(static_cast<int>(meta["denominator"]), 8);
    EXPECT_EQ(static_cast<int>(meta["countInBars"]), countIn);
    EXPECT_TRUE(static_cast<bool>(meta["click"]));
    EXPECT_TRUE(static_cast<bool>(meta["complete"]));
  }
}

TEST(RetrospectiveRecording, CountInClicksWithoutMetronomeAndOneBlockCanCrossBothEnds) {
  constexpr int rate = 8000, beat = 1600;
  ChainTestProcessor proc;
  auto& recorder = proc.recorder;
  recorder.prepare(rate);
  ASSERT_TRUE(recorder.startBars(1, 300, 3, 4, 1, false).wasOk());
  juce::AudioBuffer<float> count(2, beat);
  count.clear();
  passThrough(proc, count);
  const float accent = count.getMagnitude(0, beat);
  EXPECT_GT(accent, 0.0f);
  EXPECT_EQ(recorder.milliseconds(), 0);
  const auto position = recorder.transport();
  EXPECT_EQ(position.countIn, 2);
  EXPECT_EQ(position.beat, 2);
  EXPECT_EQ(position.bar, 0);
  juce::AudioBuffer<float> block(2, beat * 5 + 91), expected(2, beat * 3);
  block.clear();
  for (int c = 0; c < 2; ++c) {
    const auto signal = makeNoise(beat * 3, 77 + c);
    expected.copyFrom(c, 0, signal.data(), beat * 3);
    block.copyFrom(c, beat * 2, expected, c, 0, beat * 3);
    block.setSample(c, beat * 5, 0.5f);
  }
  passThrough(proc, block);
  EXPECT_TRUE(recorder.complete());
  EXPECT_GT(block.getMagnitude(0, beat), 0.0f);
  EXPECT_LT(block.getMagnitude(0, beat), accent);
  for (int c = 0; c < 2; ++c)
    EXPECT_TRUE(std::equal(expected.getReadPointer(c), expected.getReadPointer(c) + beat * 3,
                           block.getReadPointer(c, beat * 2)));
  auto take = proc.freezeRecording();
  ASSERT_NE(take, nullptr);
  TakeDirectory exported;
  ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
  checkWave(exported.dir.getChildFile("DI.wav"), rate, expected);
  checkWave(exported.dir.getChildFile("Processed.wav"), rate, expected);
}

TEST(RetrospectiveRecording, MeteredTransportSkipsInvalidCallbacksAndSavesOnlyPlayedFrames) {
  ChainTestProcessor proc;
  auto& recorder = proc.recorder;
  constexpr int rate = 48000, beat = 4800;
  proc.setPlayConfigDetails(2, 2, rate, beat);
  proc.prepareToPlay(rate, beat);
  ASSERT_TRUE(recorder.startBars(3, 300, 1, 8, 1, true).wasOk());
  auto render = [&](int channels, int length) {
    juce::AudioBuffer<float> block(channels, length);
    block.clear();
    passThrough(proc, block);
    return block.getMagnitude(0, length);
  };
  proc.setNonRealtime(true);
  EXPECT_EQ(render(2, beat), 0);
  proc.setNonRealtime(false);
  proc.suspendProcessing(true);
  EXPECT_EQ(render(2, beat), 0);
  proc.suspendProcessing(false);
  recorder.suspend();
  EXPECT_EQ(render(2, beat), 0);
  EXPECT_FALSE(recorder.transport().interrupted);  // no audio yet
  recorder.prepare(rate);
  EXPECT_EQ(render(3, beat), 0);
  EXPECT_EQ(recorder.transport().countIn, 1);
  proc.setTunerEnabled(true);
  proc.setTunerMuted(true);
  juce::AudioBuffer<float> muted(2, beat);
  muted.clear();
  juce::MidiBuffer midi;
  proc.processBlock(muted, midi);
  EXPECT_EQ(muted.getMagnitude(0, beat), 0);
  proc.setTunerEnabled(false);
  EXPECT_EQ(recorder.transport().bar, 1);
  EXPECT_EQ(recorder.milliseconds(), 0);
  EXPECT_EQ(proc.freezeRecording(), nullptr);
  ASSERT_TRUE(recorder.startBars(3, 300, 1, 8, 1, true).wasOk());
  EXPECT_GT(render(2, beat * 2), 0);
  EXPECT_EQ(recorder.transport().bar, 2);
  EXPECT_GT(render(1, beat - 1), 0);
  EXPECT_EQ(recorder.transport().countIn, 1);
  EXPECT_EQ(recorder.milliseconds(), 0);
  recorder.suspend();
  EXPECT_TRUE(recorder.transport().interrupted);
  recorder.prepare(rate);
  EXPECT_EQ(render(1, 2), 0);
  EXPECT_EQ(recorder.milliseconds(), 1);
  EXPECT_EQ(recorder.transport().bar, 1);
  EXPECT_FALSE(recorder.complete());
  auto take = proc.freezeRecording();
  ASSERT_NE(take, nullptr);
  TakeDirectory exported;
  ASSERT_TRUE(take->writeFolder(exported.dir).wasOk());
  const auto meta = juce::JSON::parse(exported.dir.getChildFile("Take.json"));
  EXPECT_EQ(static_cast<int>(meta["frames"]), 1);
  EXPECT_EQ(static_cast<int>(meta["channels"]), 1);
  EXPECT_FALSE(static_cast<bool>(meta["complete"]));
  EXPECT_TRUE(static_cast<bool>(meta["interrupted"]));
  ASSERT_TRUE(recorder.startBars(2, 300, 1, 8, 0, true).wasOk());
  EXPECT_FALSE(recorder.transport().interrupted);
  render(1, beat);
  recorder.suspend();
  recorder.prepare(rate);
  render(1, beat);
  EXPECT_TRUE(recorder.complete());
  EXPECT_TRUE(recorder.transport().interrupted);
  take = proc.freezeRecording();
  ASSERT_NE(take, nullptr);
  TakeDirectory resumed;
  ASSERT_TRUE(take->writeFolder(resumed.dir).wasOk());
  const auto saved = juce::JSON::parse(resumed.dir.getChildFile("Take.json"));
  EXPECT_TRUE(static_cast<bool>(saved["complete"]));
  EXPECT_TRUE(static_cast<bool>(saved["interrupted"]));
}

TEST(RetrospectiveRecording, ClickRespectsHeadroomAndStopsAtTheLastSample) {
  constexpr int beat = 4800;
  ChainTestProcessor proc;
  auto& recorder = proc.recorder;
  recorder.prepare(48000);
  ASSERT_TRUE(recorder.startBars(1, 300, 1, 8, 0, true).wasOk());
  juce::AudioBuffer<float> block(2, beat - 1);
  for (int c = 0; c < 2; ++c)
    std::fill_n(block.getWritePointer(c), beat - 1, c == 0 ? 0.999f : -0.999f);
  block.setSample(0, 7, 1.25f);
  block.setSample(1, 8, -1.5f);
  passThrough(proc, block);
  EXPECT_EQ(block.getSample(0, 7), 1.25f);
  EXPECT_EQ(block.getSample(1, 8), -1.5f);
  EXPECT_NE(block.getSample(0, 1), 0.999f);
  block.setSample(0, 7, 0);
  block.setSample(1, 8, 0);
  EXPECT_LE(block.getMagnitude(0, beat - 1), 1.0f);
  EXPECT_FALSE(recorder.complete());
  block.clear();
  passThrough(proc, block);
  EXPECT_TRUE(recorder.complete());
  EXPECT_EQ(block.getMagnitude(0, beat - 1), 0);
  juce::AudioBuffer<float> mono(1, beat);
  mono.clear();
  passThrough(proc, mono);
  EXPECT_EQ(mono.getMagnitude(0, beat), 0);
  EXPECT_TRUE(recorder.complete());
}

TEST(RetrospectiveRecording, RejectsInvalidMeterTempoCountInAndOversizedTakes) {
  t3k::RetrospectiveRecorder recorder;
  recorder.prepare(384000);
  EXPECT_TRUE(recorder.startBars(64, 20, 12, 4, 2, true).failed());
  recorder.prepare(8000);
  for (double bpm : {19.99, 300.01, std::numeric_limits<double>::quiet_NaN(),
                     std::numeric_limits<double>::infinity()})
    EXPECT_TRUE(recorder.startBars(1, bpm, 4, 4, 0, false).failed());
  for (int bars : {0, 65, std::numeric_limits<int>::max()})
    EXPECT_TRUE(recorder.startBars(bars, 120, 4, 4, 0, false).failed());
  for (int numerator : {0, 13})
    EXPECT_TRUE(recorder.startBars(1, 120, numerator, 4, 0, false).failed());
  for (int denominator : {0, 2, 16})
    EXPECT_TRUE(recorder.startBars(1, 120, 4, denominator, 0, false).failed());
  for (int countIn : {-1, 3})
    EXPECT_TRUE(recorder.startBars(1, 120, 4, 4, countIn, false).failed());
  EXPECT_FALSE(recorder.recording());
  ASSERT_TRUE(recorder.startBars(64, 300, 12, 8, 2, true).wasOk());
  EXPECT_EQ(recorder.transport().countIn, 24);
  EXPECT_TRUE(recorder.startBars(1, 20, 1, 4, 0, false).failed());
  EXPECT_EQ(recorder.stop(), nullptr);
  ASSERT_TRUE(recorder.startBars(1, 20, 1, 4, 0, false).wasOk());
  recorder.prepare(44100);
  EXPECT_FALSE(recorder.recording());
}
}  // namespace
