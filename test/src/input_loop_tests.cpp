#include "InputLoop.h"
#include "Processor.h"

#include <gtest/gtest.h>
#include <cmath>

namespace {
using Mode = InputLoop::Mode;
using Buffer = juce::AudioBuffer<float>;
auto riff(int frames = 800, double rate = 8000) {
  auto sound = std::make_shared<InputLoop::Clip>(rate, 2, frames, "Riff");
  for (int i = 0; i < frames; ++i) {
    sound->audio.setSample(0, i, 0.25f);
    sound->audio.setSample(1, i, -0.5f);
  }
  sound->frames = frames;
  return sound;
}

TEST(InputLoopTest, DryInputIsUnchangedAndCannotBeReplacedByMistake) {
  InputLoop deck;
  EXPECT_FALSE(deck.record());
  deck.prepare(8000);
  Buffer live(1, 467);
  for (int i = 0; i < 467; ++i) live.setSample(0, i, i * 0.001f);
  EXPECT_EQ(deck.input(live, InputLoop::Route::sum), -1);
  ASSERT_TRUE(deck.record());
  EXPECT_FALSE(deck.play());
  EXPECT_EQ(deck.input(live, InputLoop::Route::sum), -1);
  EXPECT_EQ(deck.saved(false), nullptr);
  ASSERT_TRUE(deck.play());
  const auto clip = deck.saved(false);
  ASSERT_NE(clip, nullptr);
  EXPECT_EQ(clip->frames, 467);
  for (int i = 0; i < 467; ++i) {
    ASSERT_EQ(live.getSample(0, i), i * 0.001f);
    ASSERT_EQ(clip->audio.getSample(1, i), live.getSample(0, i));
  }
  deck.stop();
  EXPECT_FALSE(deck.record());
  EXPECT_FALSE(deck.load(riff()));
  deck.clear(false);
  ASSERT_TRUE(deck.load(riff()));
  EXPECT_EQ(clip->audio.getSample(1, 300), 300 * 0.001f);
}

TEST(InputLoopTest, RenderStartsMidCallbackAndEndsAtTheExactFrame) {
  InputLoop deck;
  deck.prepare(8000);
  ASSERT_TRUE(deck.load(riff(773)));
  ASSERT_TRUE(deck.play());
  Buffer live(2, 200);
  live.clear();
  deck.input(live, InputLoop::Route::stereo);
  EXPECT_FLOAT_EQ(live.getSample(0, 100), 0.25f);
  EXPECT_FLOAT_EQ(live.getSample(1, 100), -0.5f);
  ASSERT_TRUE(deck.printPass());
  for (int b = 0; b < 7; ++b) {
    live.clear();
    const int offset = deck.input(live, InputLoop::Route::stereo);
    if (b == 2) EXPECT_EQ(offset, 173);
    for (int i = 0; i < 200; ++i)
      for (int c = 0; c < 2; ++c) live.setSample(c, i, float(b * 200 + i + c));
    deck.output(live, offset);
    if (b < 6) EXPECT_EQ(deck.saved(true), nullptr);
  }
  auto pass = deck.saved(true);
  ASSERT_TRUE(pass);
  EXPECT_EQ(pass->frames, 773);
  EXPECT_EQ(deck.status().mode, Mode::playing);
  EXPECT_FALSE(deck.printPass());
  for (int i = 0; i < 773; ++i) ASSERT_EQ(pass->audio.getSample(1, i), float(574 + i));
  live.clear();
  deck.input(live, InputLoop::Route::sum);
  EXPECT_FLOAT_EQ(live.getSample(0, 100), -0.125f);
  EXPECT_FLOAT_EQ(live.getSample(1, 100), -0.125f);
  deck.stop();
  live.clear();
  deck.input(live, InputLoop::Route::stereo);
  EXPECT_EQ(live.getSample(0, 100), 0);
}

TEST(InputLoopTest, PrintCompensatesReportedLatencyAcrossCallbacks) {
  InputLoop deck;
  deck.prepare(8000);
  deck.setLatency(316);
  ASSERT_TRUE(deck.load(riff(773)));
  ASSERT_TRUE(deck.play());
  Buffer live(2, 200);
  live.clear();
  deck.input(live, InputLoop::Route::sum);
  ASSERT_TRUE(deck.printPass());
  for (int b = 0; b < 9; ++b) {
    const auto offset = deck.input(live, InputLoop::Route::sum);
    for (int i = 0; i < 200; ++i) live.setSample(0, i, float(b * 200 + i));
    deck.output(live, offset);
  }
  const auto pass = deck.saved(true);
  ASSERT_TRUE(pass);
  EXPECT_EQ(pass->frames, 773);
  EXPECT_EQ(pass->audio.getSample(0, 0), 889);
  EXPECT_EQ(pass->audio.getSample(0, 772), 1661);
}

TEST(InputLoopTest, RestartAndPartialPassKeepTheOriginalRate) {
  InputLoop deck;
  deck.prepare(8000);
  ASSERT_TRUE(deck.load(riff()));
  ASSERT_TRUE(deck.play());
  Buffer live(2, 241);
  live.clear();
  deck.input(live, InputLoop::Route::sum);
  ASSERT_TRUE(deck.printPass());
  for (int i = 0; i < 3; ++i) {
    const auto offset = deck.input(live, InputLoop::Route::sum);
    deck.output(live, offset);
  }
  EXPECT_EQ(deck.status().mode, Mode::printing);
  deck.prepare(44100);
  ASSERT_TRUE(deck.saved(true));
  EXPECT_EQ(deck.saved(true)->frames, 164);
  EXPECT_EQ(deck.saved(true)->rate, 8000);
  EXPECT_FALSE(deck.play());
  deck.prepare(8000);
  EXPECT_TRUE(deck.play());
  deck.stop();
  deck.clear(true);
  EXPECT_FALSE(deck.saved(true));
  EXPECT_TRUE(deck.saved(false));
}

TEST(InputLoopTest, RecordLimitAndLargeBlocks) {
  InputLoop deck;
  deck.prepare(8000);
  Buffer live(2, 480057);
  live.clear();
  ASSERT_TRUE(deck.record());
  deck.input(live, InputLoop::Route::sum);
  EXPECT_EQ(deck.status().mode, Mode::stopped);
  ASSERT_TRUE(deck.saved(false));
  EXPECT_EQ(deck.saved(false)->frames, 480000);
  EXPECT_DOUBLE_EQ(deck.status().duration, 60.0);
  deck.clear(false);
  EXPECT_FALSE(deck.load(riff(480001)));
  EXPECT_FALSE(deck.load(riff(0)));
}

TEST(InputLoopTest, StereoWavRoundTripResamplingAndInvalidFile) {
  juce::TemporaryFile file(".wav");
  const auto original = riff();
  ASSERT_TRUE(InputLoop::write(file.getFile(), *original).wasOk());
  InputLoop::Audio decoded;
  ASSERT_TRUE(InputLoop::read(file.getFile(), 8000, decoded).wasOk());
  ASSERT_EQ(decoded->frames, 800);
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < 800; ++i) ASSERT_EQ(decoded->audio.getSample(c, i), original->audio.getSample(c, i));
  ASSERT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).wasOk());
  ASSERT_EQ(decoded->frames, 4800);
  EXPECT_NEAR(decoded->audio.getSample(0, 2500), 0.25f, 0.001f);
  ASSERT_TRUE(file.getFile().replaceWithText("No audio"));
  EXPECT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).failed());
  EXPECT_EQ(decoded->frames, 4800);
}

TEST(InputLoopTest, RateConversionPreservesBothEndsAndRejectsUltrasonicContent) {
  juce::TemporaryFile file(".wav");
  const auto clip = riff();
  clip->audio.clear();
  clip->audio.setSample(0, 0, 1.0f);
  clip->audio.setSample(0, 799, 1.0f);
  ASSERT_TRUE(InputLoop::write(file.getFile(), *clip).wasOk());
  InputLoop::Audio decoded;
  ASSERT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).wasOk());
  EXPECT_GT(decoded->audio.getSample(0, 0), 0.9f);
  EXPECT_GT(decoded->audio.getSample(0, 4794), 0.9f);
  clip->rate = 96000;
  for (int i = 0; i < 800; ++i)
    clip->audio.setSample(0, i, std::sin(i * juce::MathConstants<float>::twoPi / 3.0f));
  ASSERT_TRUE(InputLoop::write(file.getFile(), *clip).wasOk());
  ASSERT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).wasOk());
  EXPECT_LT(decoded->audio.getMagnitude(0, 100, 200), 0.001f);
}

TEST(InputLoopTest, MidiNotesRespectTempoAndEndOfTrack) {
  juce::TemporaryFile file(".mid");
  juce::MidiFile song;
  song.setTicksPerQuarterNote(480);
  juce::MidiMessageSequence conductor, guitar;
  conductor.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
  conductor.addEvent(juce::MidiMessage::tempoMetaEvent(1000000), 480.0);
  conductor.addEvent(juce::MidiMessage::endOfTrack(), 960.0);
  song.addTrack(conductor);
  auto save = [&] {
    file.getFile().deleteFile();
    juce::FileOutputStream stream(file.getFile());
    ASSERT_TRUE(song.writeTo(stream));
  };
  save();
  InputLoop::Audio decoded;
  EXPECT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).failed());
  guitar.addEvent(juce::MidiMessage::programChange(1, 7), 0.0);
  guitar.addEvent(juce::MidiMessage::noteOn(1, 45, 0.9f), 480.0);
  guitar.addEvent(juce::MidiMessage::noteOff(1, 45), 720.0);
  song.addTrack(guitar);
  save();
  ASSERT_TRUE(InputLoop::read(file.getFile(), 48000, decoded).wasOk());
  EXPECT_EQ(decoded->frames, 72000);
  EXPECT_FLOAT_EQ(decoded->audio.getMagnitude(0, 24000), 0);
  EXPECT_GT(decoded->audio.getMagnitude(24000, 24000), 0.1f);
  EXPECT_FLOAT_EQ(decoded->audio.getMagnitude(54000, 18000), 0);
}

#if JUCE_WINDOWS || JUCE_MAC || JUCE_LINUX
TEST(InputLoopTest, RightInputFeedsTheSharedBranchFromAStereoFile) {
  using AP = juce::AudioProcessor;
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Standalone);
  auto proc = std::make_unique<TONE3000Processor>();
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Undefined);
  proc->setPlayConfigDetails(2, 2, 48000, 128);
  proc->prepareToPlay(48000, 128);
  proc->setStereoMode(true);
  auto state = proc->getChainState(-1);
  ASSERT_TRUE(proc->setChainBranch("left", (*state["chain"].getArray())[0]["blockId"].toString().toStdString()));
  proc->setInputMode(TONE3000Processor::InputMode::Right);
  auto* deck = proc->practiceLoop();
  ASSERT_TRUE(deck);
  auto clip = riff(24000, 48000);
  clip->audio.clear();
  for (int i = 0; i < 24000; ++i) clip->audio.setSample(1, i, 0.2f * std::sin(i * 0.05f));
  ASSERT_TRUE(deck->load(clip));
  ASSERT_TRUE(deck->play());
  Buffer live(2, 128);
  juce::MidiBuffer midi;
  for (int i = 0; i < 100; ++i) {
    live.clear();
    proc->processBlock(live, midi);
  }
  EXPECT_GT(live.getMagnitude(0, 0, 128), 0.1f);
  EXPECT_GT(live.getMagnitude(1, 0, 128), 0.1f);
  proc->startAutoOffset();
  EXPECT_FALSE(deck->play());
  proc->releaseResources();
}

TEST(InputLoopTest, PrintedPulseStaysAlignedAtDeviceRates) {
  for (int hz : {44100, 48000, 96000}) {
    SCOPED_TRACE(hz);
    using AP = juce::AudioProcessor;
    AP::setTypeOfNextNewPlugin(AP::wrapperType_Standalone);
    auto proc = std::make_unique<TONE3000Processor>();
    AP::setTypeOfNextNewPlugin(AP::wrapperType_Undefined);
    proc->parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
    proc->setPlayConfigDetails(2, 2, hz, 128);
    proc->prepareToPlay(hz, 128);
    auto* deck = proc->practiceLoop();
    ASSERT_NE(deck, nullptr);
    constexpr int frames = 6011, pulse = 2731;
    auto clip = riff(frames, hz);
    clip->audio.clear();
    // A one-frame impulse can fall between decimation phases at 96 kHz.
    // A short, smooth pulse survives the trip through the 48 kHz chain.
    for (int c = 0; c < 2; ++c)
      for (int i = -24; i <= 24; ++i)
        clip->audio.setSample(c, pulse + i, 0.5f * static_cast<float>(std::exp(-0.5 * i * i / 16.0)));
    ASSERT_TRUE(deck->load(clip));
    ASSERT_TRUE(deck->play());
    Buffer live(2, 128);
    juce::MidiBuffer midi;
    for (int i = 0; i < 240; ++i) {
      if (i == 112) ASSERT_TRUE(deck->printPass());
      live.clear();
      proc->processBlock(live, midi);
    }
    const auto pass = deck->saved(true);
    ASSERT_TRUE(pass);
    ASSERT_EQ(pass->frames, frames);
    for (int c = 0; c < 2; ++c) {
      const auto* samples = pass->audio.getReadPointer(c);
      int peak = 0;
      for (int i = 1; i < frames; ++i)
        if (std::abs(samples[i]) > std::abs(samples[peak])) peak = i;
      EXPECT_GT(samples[peak], 0.1f);
      EXPECT_NEAR(peak, pulse, 1);
    }
    proc->releaseResources();
  }
}

TEST(InputLoopTest, StandaloneTapsTheActualProcessorAndStopsForTuner) {
  using AP = juce::AudioProcessor;
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Standalone);
  auto proc = std::make_unique<TONE3000Processor>();
  AP::setTypeOfNextNewPlugin(AP::wrapperType_Undefined);
  proc->setPlayConfigDetails(2, 2, 48000, 128);
  proc->prepareToPlay(48000, 128);
  auto* deck = proc->practiceLoop();
  ASSERT_TRUE(deck);
  Buffer live(2, 128);
  juce::MidiBuffer midi;
  ASSERT_TRUE(deck->record());
  for (int i = 0; i < 12; ++i) {
    for (int j = 0; j < 128; ++j) {
      const auto sample = 0.25f * std::sin((i * 128 + j) * 0.08f);
      live.setSample(0, j, sample);
      live.setSample(1, j, sample);
    }
    proc->processBlock(live, midi);
  }
  ASSERT_TRUE(deck->play());
  ASSERT_EQ(deck->saved(false)->frames, 1536);
  for (int i = 0; i < 8; ++i) {
    live.clear();
    proc->processBlock(live, midi);
  }
  ASSERT_TRUE(deck->printPass());
  Buffer heard(2, 1536);
  for (int i = 0; i < 16; ++i) {
    live.clear();
    proc->processBlock(live, midi);
    if (i >= 4) heard.copyFrom(0, (i - 4) * 128, live, 0, 0, 128);
  }
  const auto pass = deck->saved(true);
  ASSERT_TRUE(pass);
  EXPECT_GT(heard.getMagnitude(0, 0, 1536), 0.1f);
  for (int i = 0; i < 1536; ++i) ASSERT_EQ(pass->audio.getSample(0, i), heard.getSample(0, i));
  proc->setTunerEnabled(true);
  EXPECT_EQ(deck->status().mode, Mode::stopped);
  EXPECT_FALSE(deck->play());
  proc->setTunerEnabled(false);
  // Finish the handoff to live input before restarting from frame zero.
  for (int i = 0; i < 3; ++i) {
    live.clear();
    proc->processBlock(live, midi);
  }
  EXPECT_TRUE(deck->play());
  proc->releaseResources();
  EXPECT_FALSE(deck->play());
  auto hosted = std::make_unique<TONE3000Processor>();
  EXPECT_EQ(hosted->practiceLoop(), nullptr);
}
#endif
}  // namespace
