// IRs load directly from the model cache. Older builds used "*_ir.wav"
// temp files and builds through v0.0.2 never deleted them (github issue #25).
// Keep covering their startup sweep alongside the in-memory loader.

#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <set>
#include <vector>

namespace {

juce::File osTempDir() { return juce::File::getSpecialLocation(juce::File::tempDirectory); }

// Both the UUID and the TemporaryFile names used by older loaders end in "_ir.wav".
std::set<juce::String> irTempLeaves() {
  std::set<juce::String> names;
  for (const auto& f : osTempDir().findChildFiles(juce::File::findFiles, false, "*_ir.wav"))
    names.insert(f.getFileName());
  return names;
}

// True once no "*_ir.wav" beyond `before` remains in the OS temp dir. A
// leaked file sits there forever, so waiting out transients (another test
// process mid-load) can never mask a real leak; on timeout the stragglers
// are reported by name.
bool noNewIrTempFilesSettle(const std::set<juce::String>& before, int timeoutMs = 10000) {
  const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
  for (;;) {
    std::vector<juce::String> added;
    for (const auto& name : irTempLeaves())
      if (before.count(name) == 0)
        added.push_back(name);
    if (added.empty())
      return true;
    if (juce::Time::getMillisecondCounter() >= deadline) {
      for (const auto& name : added)
        ADD_FAILURE() << "leaked IR temp file: " << name.toStdString();
      return false;
    }
    juce::Thread::sleep(50);
  }
}

// Restore a mono chain of the given blocks through the real state path.
void restoreMonoChain(ChainTestProcessor& proc, std::initializer_list<juce::ValueTree> blocks) {
  juce::ValueTree state("ChainSnapshot");
  state.setProperty("stereoEnabled", false, nullptr);
  juce::ValueTree lane("ChainBlocks");
  for (const auto& block : blocks)
    lane.appendChild(block, nullptr);
  state.appendChild(lane, nullptr);
  state.appendChild(juce::ValueTree("RightChainBlocks"), nullptr);
  proc.restoreFromTree(state);
}

// An IR block whose ModelCache holds unreadable bytes.
juce::ValueTree makeJunkIrBlockTree(const juce::String& blockId, int toneId, int modelId) {
  juce::ValueTree block = makeIrBlockTree(blockId, toneId, modelId);
  juce::MemoryBlock junk(256);
  junk.fillWith(0x5a);  // no RIFF header, so no WAV reader will open it
  block.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(junk), nullptr);
  return block;
}

// Exercise the real cache path with an IR whose rate and taps we control.
void restoreIr(ChainTestProcessor& proc, const juce::AudioBuffer<float>& samples, double rate) {
  juce::MemoryBlock bytes;
  std::unique_ptr<juce::OutputStream> stream =
      std::make_unique<juce::MemoryOutputStream>(bytes, false);
  const auto options = juce::AudioFormatWriterOptions{}
                           .withSampleRate(rate)
                           .withNumChannels(samples.getNumChannels())
                           .withBitsPerSample(16);
  {
    auto writer = juce::WavAudioFormat().createWriterFor(stream, options);
    ASSERT_NE(writer, nullptr);
    ASSERT_TRUE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
  }
  auto block = makeIrBlockTree("blk-ir", 1, 100);
  block.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(bytes), nullptr);
  restoreMonoChain(proc, {block});
  ASSERT_TRUE(waitForChainLoaded(proc));
}

// Wait until the block reports loadFailed through the UI-facing chain state.
bool waitForBlockLoadFailed(TONE3000Processor& proc, const juce::String& blockId,
                            int timeoutMs = 20000) {
  const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
  while (juce::Time::getMillisecondCounter() < deadline) {
    const juce::var state = proc.getChainState(-1);
    if (const auto* lane = state["chain"].getArray())
      for (const auto& item : *lane)
        if (item["blockId"].toString() == blockId && static_cast<bool>(item["loadFailed"]))
          return true;
    juce::Thread::sleep(20);
  }
  return false;
}

}  // namespace

TEST(IrTempFileTest, SuccessfulIrLoadsLeaveNoTempFiles) {
  const auto before = irTempLeaves();

  ChainTestProcessor proc;
  // A short cab IR and a long stereo reverb IR: the reverb also builds the
  // true-stereo convolver alongside the mono fallback.
  restoreMonoChain(proc, {makeIrBlockTree("blk-cab", 1, 100, "cab-ir-test.wav"),
                          makeIrBlockTree("blk-verb", 2, 101, "reverb-ir-stereo-test.wav")});
  ASSERT_TRUE(waitForChainLoaded(proc));

  EXPECT_TRUE(noNewIrTempFilesSettle(before));
}

TEST(IrLoadTest, ShortStereoKeepsBothKernelsAfterHostBlockSizeChange) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 256);
  proc.prepareToPlay(kFs, 256);

  // The stereo trim starts at the right tap. The left tap follows 64
  // file samples later, or 32 samples after resampling to the chain rate.
  juce::AudioBuffer<float> taps(2, 256);
  taps.clear();
  taps.setSample(1, 32, 0.75f);
  taps.setSample(0, 96, 0.75f);
  taps.setSample(0, 224, 0.001f);  // leave room for the downsampling filter after the main taps
  ASSERT_NO_FATAL_FAILURE(restoreIr(proc, taps, 96000));
  proc.setPlayConfigDetails(2, 2, kFs, 64);
  proc.prepareToPlay(kFs, 64);

  const auto in = makeNoise(32768, 42, 0.2f);
  const auto [left, right] = processStereo(proc, in, 64);
  EXPECT_EQ(bestCorrelationLag(left, right, 16384, 8192, 64), 32);
  EXPECT_GT(settledMaxChannelDiff(left, right, 16384), 1e-3f);

  ASSERT_TRUE(proc.setBlockIrStereo("blk-ir", false));
  const auto [monoL, monoR] = processStereo(proc, in, 64);
  // Independent channel processing can differ by roundoff on Apple Silicon.
  // Require exact temporal alignment and less than -120 dBFS residual.
  EXPECT_EQ(bestCorrelationLag(monoL, monoR, 16384, 8192, 64), 0);
  EXPECT_LT(settledMaxChannelDiff(monoL, monoR, 16384), 1e-6f);
  EXPECT_GT(*std::max_element(monoL.begin() + 16384, monoL.end()), 1e-4f);
}

TEST(IrLoadTest, ExtraFileChannelsAffectNormalizationButNotTheStereoKernels) {
  auto in = makeNoise(32768, 61, 0.2f);
  std::fill_n(in.begin(), 16384, 0.0f);  // let the dry-to-wet entry fade finish in silence
  std::vector<float> stereoLeft, stereoRight;
  for (int channels : {2, 3}) {
    ChainTestProcessor proc;
    proc.setPlayConfigDetails(2, 2, kFs, 64);
    proc.prepareToPlay(kFs, 64);
    juce::AudioBuffer<float> taps(channels, 128);
    taps.clear();
    taps.setSample(0, 0, 0.75f);
    taps.setSample(1, 16, 0.75f);
    // Eight equal taps instead of two quadruple energy and halve gain.
    if (channels == 3)
      for (int i = 1; i <= 6; ++i)
        taps.setSample(2, i, 0.75f);
    ASSERT_NO_FATAL_FAILURE(restoreIr(proc, taps, kFs));
    const auto [left, right] = processStereo(proc, in, 64);
    if (channels == 2) {
      ASSERT_GT(*std::max_element(left.begin() + 16384, left.end()), 1e-4f);
      ASSERT_EQ(bestCorrelationLag(right, left, 16384, 8192, 32), 16);
      stereoLeft = left;
      stereoRight = right;
    } else {
      for (size_t i = 16384; i < left.size(); ++i) {
        ASSERT_NEAR(left[i], 0.5f * stereoLeft[i], 1e-6f);
        ASSERT_NEAR(right[i], 0.5f * stereoRight[i], 1e-6f);
      }
    }
  }
}

TEST(IrLoadTest, CapsAtTenFileSecondsBeforeTrimAndResampling) {
  constexpr int rate = 22050;
  juce::AudioBuffer<float> taps(1, 11 * rate);
  taps.clear();
  taps.setSample(0, rate, 0.5f);
  taps.setSample(0, 10 * rate - 1, 0.5f);
  taps.setSample(0, 11 * rate - 1, 0.5f);
  ChainTestProcessor proc;
  ASSERT_NO_FATAL_FAILURE(restoreIr(proc, taps, rate));
  EXPECT_DOUBLE_EQ(proc.getTailLengthSeconds(), 9.0);
}

TEST(IrLoadTest, SilentKernelStaysSilent) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 256);
  proc.prepareToPlay(kFs, 256);
  juce::AudioBuffer<float> taps(1, 4096);
  taps.clear();
  ASSERT_NO_FATAL_FAILURE(restoreIr(proc, taps, kFs));
  const auto [left, right] = processStereo(proc, makeNoise(65536, 7, 0.25f), 256);
  for (const auto* channel : {&left, &right})
    for (size_t i = 48000; i < channel->size(); ++i)
      ASSERT_NEAR((*channel)[i], 0.0f, 1e-6f);
}

TEST(IrTempFileTest, FailedIrLoadLeavesNoTempFile) {
  const auto before = irTempLeaves();

  ChainTestProcessor proc;
  restoreMonoChain(proc, {makeJunkIrBlockTree("blk-junk", 1, 100)});
  ASSERT_TRUE(waitForBlockLoadFailed(proc, "blk-junk"));

  EXPECT_TRUE(noNewIrTempFilesSettle(before));
}

TEST(IrTempFileTest, SweepRemovesOnlyStaleIrTempFiles) {
  // A private directory stands in for the OS temp dir, so the test owns
  // every file the sweep sees (the once-per-process startup sweep scans only
  // the temp root, never this subdirectory).
  const juce::File dir = osTempDir().getChildFile("t3k-sweep-test-" + juce::Uuid().toString());
  ASSERT_TRUE(dir.createDirectory());

  const auto makeFileAgedHours = [&dir](const juce::String& name, double hours) {
    const juce::File f = dir.getChildFile(name);
    EXPECT_TRUE(f.replaceWithText("x"));
    if (hours > 0)
      EXPECT_TRUE(f.setLastModificationTime(juce::Time::getCurrentTime() -
                                            juce::RelativeTime::hours(hours)));
    return f;
  };

  // The two leaked shapes: an old build's uuid-named file and a crashed
  // build's TemporaryFile, both well past the hour age guard.
  const juce::File leaked = makeFileAgedHours(juce::Uuid().toString() + "_ir.wav", 2.0);
  const juce::File crashLeftover = makeFileAgedHours("temp_ab12cd34_ir.wav", 2.0);
  // A concurrent instance's in-flight file (fresh) and a stale file that
  // merely lives in the same directory: both must survive.
  const juce::File inFlight = makeFileAgedHours(juce::Uuid().toString() + "_ir.wav", 0.0);
  const juce::File foreign = makeFileAgedHours("somebody-elses.wav", 2.0);

  EXPECT_EQ(TONE3000Processor::sweepLeakedIrTempFiles(dir), 2);
  EXPECT_FALSE(leaked.existsAsFile());
  EXPECT_FALSE(crashLeftover.existsAsFile());
  EXPECT_TRUE(inFlight.existsAsFile());
  EXPECT_TRUE(foreign.existsAsFile());

  EXPECT_TRUE(dir.deleteRecursively());
}
