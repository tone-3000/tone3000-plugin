#include "chain_test_helpers.h"

#include <chrono>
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
  {
    t3k::RetrospectiveRecorder::Block tap(proc.recorder, stereo, proc);
  }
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
  }
  recorder.prepare(192000);
  for (int duration : {0, 14, 120, 181, std::numeric_limits<int>::max()})
    EXPECT_TRUE(recorder.start(duration).failed());
  EXPECT_FALSE(recorder.recording());
}
}  // namespace
