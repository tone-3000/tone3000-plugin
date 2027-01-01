#include "PracticeRenderer.h"
#include "Processor.h"

#include <gtest/gtest.h>
#include <chrono>
#include <thread>

namespace {
using t3k::PracticePlayer;
using t3k::practice::Packet;
using t3k::practice::Renderer;
using Take = PracticePlayer::Take;

template <class Test>
bool until(Test done) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}

juce::AudioBuffer<float> tone(int rate, double hz, bool opposite = false) {
  juce::AudioBuffer<float> source(2, rate);
  for (int i = 0; i < rate; ++i) {
    const auto sample = static_cast<float>(0.25 * std::sin(i * hz * juce::MathConstants<double>::twoPi / rate));
    source.setSample(0, i, sample);
    source.setSample(1, i, opposite ? -sample : sample);
  }
  return source;
}

bool writeTrack(const juce::File& file, juce::AudioFormat& format, int rate = 48000) {
  std::unique_ptr<juce::OutputStream> out = file.createOutputStream();
  if (!out) return false;
  const auto options = juce::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(2).withBitsPerSample(24);
  const auto writer = format.createWriterFor(out, options);
  return writer && writer->writeFromAudioSampleBuffer(tone(rate, 500), 0, rate);
}

TEST(PracticeRenderer, TempoChangesDurationAndPitchStaysIndependentAcrossRates) {
  const auto input = tone(44100, 440, true);
  for (const int semitones : {0, 12, -12}) {
    PracticePlayer::Settings s;
    s.speed = 50;
    s.semitones = semitones;
    Renderer renderer;
    renderer.reset(input, 44100, 48000, s, 0);
    Packet p;
    int count = 0, rising = 0;
    float previous = 0;
    while (count < 100000 && renderer.render(p)) {
      for (int i = 0; i < p.frames; ++i) {
        const float x = p.audio[0][i];
        if (previous <= 0 && x > 0) ++rising;
        previous = x;
        ASSERT_TRUE(std::isfinite(x));
        ASSERT_FLOAT_EQ(-x, p.audio[1][i]);
      }
      count += p.frames;
    }
    EXPECT_EQ(count, 96000);
    EXPECT_NEAR(rising / 2.0, 440 * std::exp2(semitones / 12.0), 5.0);
    EXPECT_TRUE(p.last);
  }
}

TEST(PracticeRenderer, PitchDownKeepsAttacksAtStartSeekAndLoopRestart) {
  juce::AudioBuffer<float> input(2, 48000);
  input.clear();
  for (int start : {0, 6000, 12000})
    input.setSample(0, start + 240, 1.0f);  // attack 5 ms after the cursor
  PracticePlayer::Settings s;
  s.semitones = -12;
  Renderer renderer;
  Packet packet;
  for (double seek : {0.0, 0.125}) {
    renderer.reset(input, 48000, 48000, s, seek);
    ASSERT_TRUE(renderer.render(packet));
    ASSERT_GT(packet.frames, 480);
    EXPECT_NEAR(packet.audio[0][480], 1.0f, 1e-5f);
  }
  s.loop = true;
  s.a = 0.25;
  s.b = 0.5;
  renderer.reset(input, 48000, 48000, s, s.a);
  int starts = 0;
  for (int i = 0; i < 40 && starts < 3; ++i) {
    ASSERT_TRUE(renderer.render(packet));
    if (packet.start == s.a) {
      ASSERT_GT(packet.frames, 480);
      EXPECT_NEAR(packet.audio[0][480], 1.0f, 1e-5f);
      ++starts;
    }
  }
  EXPECT_EQ(starts, 3);
}

TEST(PracticeRenderer, LoopContainsNoOutsideAudioAndTrainerStopsAtFullSpeed) {
  auto input = tone(48000, 400);
  input.clear(12000, 24000);
  PracticePlayer::Settings s;
  s.a = 0.25;
  s.b = 0.75;
  s.loop = s.trainer = true;
  s.speed = 90;
  Renderer renderer;
  renderer.reset(input, 48000, 48000, s, s.a);
  Packet packet;
  int passes = 0;
  for (int i = 0; i < 120 && passes < 4; ++i) {
    ASSERT_TRUE(renderer.render(packet));
    EXPECT_FALSE(packet.last);
    EXPECT_GE(packet.start, s.a);
    EXPECT_LT(packet.start, s.b);
    if (packet.start == s.a) {
      EXPECT_EQ(packet.speed, std::min(90 + 5 * passes, 100));
      ++passes;
    }
    for (int j = 0; j < packet.frames; ++j) ASSERT_EQ(packet.audio[0][j], 0);
  }
  EXPECT_EQ(passes, 4);
}

TEST(PracticeRenderer, ReductionCutsBassOrCentredMidrangeButPreservesStereoSides) {
  const auto rms = [](double frequency, PracticePlayer::Reduction reduction, bool opposite) {
    const auto input = tone(48000, frequency, opposite);
    PracticePlayer::Settings s;
    s.reduction = reduction;
    Renderer renderer;
    renderer.reset(input, 48000, 48000, s, 0);
    Packet p;
    renderer.render(p);
    renderer.render(p);
    double sum = 0;
    for (int i = 0; i < p.frames; ++i) sum += p.audio[0][i] * p.audio[0][i];
    return std::sqrt(sum / p.frames);
  };
  using R = PracticePlayer::Reduction;
  EXPECT_LT(rms(50, R::bass, false), 0.35 * rms(50, R::none, false));
  EXPECT_LT(rms(900, R::guitar, false), 0.4 * rms(900, R::none, false));
  EXPECT_NEAR(rms(900, R::guitar, true), rms(900, R::none, true), 1e-6);
}

TEST(PracticePlayer, RejectsBadAudioThenLoadsAiffAndSeeksPastQueuedAudio) {
  juce::TemporaryFile invalid(".wav"), track(".aiff");
  ASSERT_TRUE(invalid.getFile().replaceWithText("not audio"));
  juce::AiffAudioFormat aiff;
  ASSERT_TRUE(writeTrack(track.getFile(), aiff, 44100));
  PracticePlayer player;
  player.prepare(48000);
  player.setEnabled(true);
  player.load(invalid.getFile());
  ASSERT_TRUE(until([&] { return !player.state().loading; }));
  EXPECT_TRUE(player.state().message.isNotEmpty());
  EXPECT_EQ(player.state().duration, 0);
  player.load(track.getFile());
  ASSERT_TRUE(until([&] { return player.state().ready; }));
  EXPECT_NEAR(player.state().duration, 1, 0.001);
  player.seek(0.73);
  juce::AudioBuffer<float> block(2, 480);
  block.clear();
  ASSERT_TRUE(until([&] {
    player.mix(block, true);
    return player.state().ready;
  }));
  EXPECT_EQ(block.getMagnitude(0, 480), 0);
  player.play(true);
  player.mix(block, true);
  EXPECT_GT(block.getMagnitude(0, 480), 0.05);
  EXPECT_NEAR(player.state().position, 0.74, 0.001);
  player.seek(player.state().duration);
  EXPECT_FALSE(player.state().playing);
  player.play(true);
  EXPECT_TRUE(player.state().playing);
  EXPECT_EQ(player.state().position, 0);
  player.prepare(96000);
  EXPECT_FALSE(player.state().playing);
  player.setEnabled(false);
  EXPECT_EQ(player.state().duration, 0);
}

TEST(PracticePlayer, PauseFadeSpansShortCallbacksWithoutAdvancingTheTrack) {
  juce::TemporaryFile track(".wav");
  juce::WavAudioFormat wav;
  ASSERT_TRUE(writeTrack(track.getFile(), wav));
  for (int size : {64, 32, 7}) {
    SCOPED_TRACE(size);
    PracticePlayer player;
    player.prepare(48000);
    player.setEnabled(true);
    player.load(track.getFile());
    ASSERT_TRUE(until([&] { return player.state().ready; }));
    player.play(true);
    juce::AudioBuffer<float> lead(2, 256), block(2, size);
    lead.clear();
    player.mix(lead, true);
    const auto last = lead.getSample(0, 255);
    ASSERT_GT(std::abs(last), 0.05f);
    player.play(false);
    const auto position = player.state().position;
    for (int start = 0; start < 80; start += size) {
      block.clear();
      player.mix(block, true);
      for (int i = 0; i < size; ++i)
        EXPECT_FLOAT_EQ(block.getSample(0, i), last * std::max(0.0f, 1.0f - (start + i) / 64.0f));
    }
    EXPECT_EQ(player.state().position, position);
  }
}

TEST(PracticePlayer, DeviceWarningClearsWhenTheDeviceReturns) {
  juce::TemporaryFile track(".wav"), destination(".wav");
  juce::WavAudioFormat wav;
  ASSERT_TRUE(writeTrack(track.getFile(), wav));
  PracticePlayer player;
  player.setEnabled(true);
  player.record(destination.getFile());
  EXPECT_TRUE(player.state().message.isNotEmpty());
  player.prepare(48000);
  EXPECT_TRUE(player.state().message.isEmpty());

  player.load(track.getFile());
  ASSERT_TRUE(until([&] { return player.state().ready; }));
  player.prepare(0);
  player.play(true);
  EXPECT_FALSE(player.state().playing);
  EXPECT_TRUE(player.state().message.isNotEmpty());
  player.prepare(48000);
  player.play(true);
  EXPECT_TRUE(player.state().playing);
  EXPECT_TRUE(player.state().message.isEmpty());
  EXPECT_EQ(player.state().name, track.getFile().getFileName());
}

TEST(PracticePlayer, LateWriteOrFlushFailureKeepsUnverifiedAudioWithoutPublishing) {
  constexpr int blockFrames = 1024;
  struct FailingStream final : juce::FileOutputStream {
    FailingStream(const juce::File& file, bool& failed, std::atomic<bool>& written)
        : FileOutputStream(file), writeFailed(failed), audioWritten(written) {}
    bool write(const void* data, size_t count) override {
      // Reject all writes after the first audio block, including header rewrites.
      if (audioWritten.load()) {
        writeFailed = true;
        return false;
      }
      if (!FileOutputStream::write(data, count)) return false;
      if (count == 6 * blockFrames) audioWritten.store(true);
      return true;
    }
    bool& writeFailed;
    std::atomic<bool>& audioWritten;
  };
  for (bool onFlush : {false, true}) {
    SCOPED_TRACE(onFlush);
    juce::TemporaryFile destination(".wav");
    std::atomic<bool> written{false};
    PracticePlayer player([&](const juce::File& file, bool& failed) {
      return std::make_unique<FailingStream>(file, failed, written);
    });
    player.prepare(48000);
    player.setEnabled(true);
    player.record(destination.getFile());
    ASSERT_TRUE(until([&] { return player.state().take == Take::recording; }));
    auto input = tone(48000, 440, true);
    input.setSize(2, blockFrames, true);
    player.capture(input, true);
    ASSERT_TRUE(until([&] { return written.load(); }));
    if (onFlush)
      player.stopRecording();
    else
      player.capture(input, true);  // the failed second write stops recording
    ASSERT_TRUE(until([&] { return player.state().take == Take::idle; }));
    const auto result = player.state();
    const auto recovery = result.recoveredTake;
    EXPECT_FALSE(destination.getFile().exists());
    ASSERT_TRUE(recovery != juce::File() && recovery != destination.getFile());
    juce::TemporaryFile cleanup(recovery, recovery);
    EXPECT_EQ(recovery.getParentDirectory(), destination.getFile().getParentDirectory());
    EXPECT_TRUE(result.message.contains("Unverified") && result.message.contains(recovery.getFileName()));
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(recovery));
    ASSERT_TRUE(reader != nullptr);
    ASSERT_EQ(reader->lengthInSamples, input.getNumSamples());
    juce::AudioBuffer<float> decoded(2, input.getNumSamples());
    ASSERT_TRUE(reader->read(&decoded, 0, decoded.getNumSamples(), 0, true, true));
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < decoded.getNumSamples(); ++i)
        ASSERT_NEAR(decoded.getSample(c, i), input.getSample(c, i), 1e-6f);
  }
}

TEST(PracticePlayer, LateFilenameConflictPreservesTheOtherFileAndTheRecoverableTake) {
  juce::TemporaryFile destination(".wav");
  const auto input = tone(48000, 440, true);
  juce::File recovery;
  {
    juce::TemporaryFile track(".wav");
    juce::WavAudioFormat wav;
    ASSERT_TRUE(writeTrack(track.getFile(), wav));
    PracticePlayer player;
    player.prepare(48000);
    player.setEnabled(true);
    player.load(track.getFile());
    ASSERT_TRUE(until([&] { return player.state().ready; }));
    player.record(destination.getFile());
    ASSERT_TRUE(until([&] { return player.state().take == Take::recording; }));
    player.capture(input, true);
    // A competing save wins the name while this take is still open.
    ASSERT_TRUE(destination.getFile().replaceWithText("other program"));
    player.stopRecording();
    ASSERT_TRUE(until([&] { return player.state().take == Take::idle; }));
    const auto result = player.state();
    recovery = result.recoveredTake;
    ASSERT_TRUE(recovery != juce::File() && recovery != destination.getFile());
    ASSERT_TRUE(recovery.getParentDirectory() == destination.getFile().getParentDirectory());
    ASSERT_TRUE(recovery.getFileName().startsWith("T3K-") && recovery.hasFileExtension("wav"));
    EXPECT_TRUE(result.message.contains(recovery.getFileName()));
    player.play(true);
    EXPECT_EQ(player.state().message, result.message);
    EXPECT_TRUE(destination.getFile().loadFileAsString() == "other program");
  }
  // The fallback is a closed, playable file even after processor shutdown.
  juce::TemporaryFile cleanup(recovery, recovery);
  EXPECT_TRUE(destination.getFile().loadFileAsString() == "other program");
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(recovery));
  ASSERT_TRUE(reader != nullptr);
  ASSERT_EQ(reader->lengthInSamples, input.getNumSamples());
  EXPECT_EQ(reader->sampleRate, 48000);
  EXPECT_EQ(reader->bitsPerSample, 24u);
  juce::AudioBuffer<float> decoded(2, 256);
  const int start = input.getNumSamples() - decoded.getNumSamples();
  ASSERT_TRUE(reader->read(&decoded, 0, decoded.getNumSamples(), start, true, true));
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < decoded.getNumSamples(); ++i)
      ASSERT_NEAR(decoded.getSample(c, i), input.getSample(c, start + i), 1e-6f);
}

TEST(PracticePlayer, DoesNotOverwriteAndDeviceStopFinalisesTheRecordedSamples) {
  juce::TemporaryFile existing(".wav"), output(".wav");
  ASSERT_TRUE(existing.getFile().replaceWithText("original"));
  PracticePlayer player;
  player.prepare(48000);
  player.setEnabled(true);
  player.record(existing.getFile());
  ASSERT_TRUE(until([&] { return player.state().take == Take::idle; }));
  EXPECT_TRUE(existing.getFile().loadFileAsString() == "original");
  EXPECT_TRUE(player.state().recoveredTake == juce::File());
  EXPECT_TRUE(player.state().message.isNotEmpty());
  player.record(output.getFile());
  ASSERT_TRUE(until([&] { return player.state().take == Take::recording; }));
  auto input = tone(48000, 500, true);
  player.capture(input, false);
  player.prepare(0);
  ASSERT_TRUE(until([&] { return player.state().take == Take::idle; }));
  EXPECT_TRUE(player.state().recoveredTake == juce::File());
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(output.getFile()));
  ASSERT_TRUE(reader != nullptr);
  EXPECT_EQ(reader->lengthInSamples, 48000);
  EXPECT_EQ(reader->bitsPerSample, 24u);
  EXPECT_EQ(reader->sampleRate, 48000);
  EXPECT_EQ(reader->numChannels, 2u);
  juce::AudioBuffer<float> decoded(2, 512);
  ASSERT_TRUE(reader->read(&decoded, 0, 512, 0, true, true));
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < 512; ++i) ASSERT_NEAR(decoded.getSample(c, i), input.getSample(0, i), 1e-6f);
}

TEST(PracticeProcessor, DesktopStandaloneOnlyAndTakeMatchesPostRigMix) {
  using AP = juce::AudioProcessor;
  {
    TONE3000Processor hosted;
    EXPECT_EQ(hosted.practicePlayer(), nullptr);
  }
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Standalone);
  auto processor = std::make_unique<TONE3000Processor>();
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Undefined);
  auto* player = processor->practicePlayer();
  ASSERT_TRUE(player != nullptr);
  juce::TemporaryFile track(".wav"), output(".wav");
  juce::WavAudioFormat wav;
  ASSERT_TRUE(writeTrack(track.getFile(), wav));
  processor->parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  processor->setPlayConfigDetails(2, 2, 48000, 512);
  processor->prepareToPlay(48000, 512);
  EXPECT_EQ(processor->getLatencySamples(), 0);
  player->setEnabled(true);
  player->load(track.getFile());
  ASSERT_TRUE(until([&] { return player->state().ready; }));
  player->record(output.getFile());
  ASSERT_TRUE(until([&] { return player->state().take == Take::recording; }));
  player->play(true);
  juce::AudioBuffer<float> block(2, 256), decoded(2, 768);
  block.clear();
  juce::MidiBuffer midi;
  processor->processBlock(block, midi);
  EXPECT_GT(block.getMagnitude(0, 256), 0.05f);
  EXPECT_LT(block.getMagnitude(0, 256), 0.14f);

  // The next input is in phase with the backing and reaches the mix
  // through the rig. Both blocks fit in the already primed 20 ms packet.
  const auto live = tone(48000, 500);
  juce::AudioBuffer<float> mixed(2, 512);
  for (int c = 0; c < 2; ++c) mixed.copyFrom(c, 0, live, c, 256, 512);
  processor->processBlock(mixed, midi);
  EXPECT_GT(mixed.getMagnitude(0, 512), 0.32f);
  player->stopRecording();
  ASSERT_TRUE(until([&] { return player->state().take == Take::idle; }));
  EXPECT_TRUE(player->state().message.isNotEmpty());
  player->play(false);
  player->play(true);
  EXPECT_TRUE(player->state().message.isEmpty());
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(output.getFile()));
  ASSERT_TRUE(reader != nullptr);
  ASSERT_EQ(reader->lengthInSamples, 768);
  ASSERT_TRUE(reader->read(&decoded, 0, 768, 0, true, true));
  for (int c = 0; c < 2; ++c) {
    for (int i = 0; i < 256; ++i) ASSERT_NEAR(decoded.getSample(c, i), block.getSample(c, i), 1e-6f);
    for (int i = 0; i < 512; ++i) ASSERT_NEAR(decoded.getSample(c, i + 256), mixed.getSample(c, i), 1e-6f);
  }
  processor->releaseResources();
}

}  // namespace
