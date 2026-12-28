// IR CPU and sound vs the host's *promised* maximum block size (github issue
// #146).
//
// Ardour promises 8192 to every LV2 plugin while running 64-sample cycles. A
// convolver that sizes its FFT partition from the promise and runs a full FFT
// pair on every call (juce::dsp::Convolution) makes one IR block cost ~85% of
// a core there. IrConvolver has one partition size and takes blocks of any
// size, so neither the promise nor the callback size should show.
//
// Two guards, through the whole processor (island, tail, normalization):
//  - CPU: 3x between an honest and an oversized promise leaves margin for a
//    busy machine (it was ~45x), as does the fastest of several runs;
//  - sound: the same audio whatever block size the host promises or delivers,
//    and the same as juce::dsp::Convolution makes of the file.
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

namespace {

constexpr int kRealBlock = 64;

// A processor with one IR block loaded and ready, prepared as a host that
// promised `promisedBlock` would prepare it.
std::unique_ptr<ChainTestProcessor> makeIrProcessor(const char* irFile, const juce::String& gear,
                                                    int promisedBlock) {
  auto proc = std::make_unique<ChainTestProcessor>();
  proc->setPlayConfigDetails(2, 2, kFs, promisedBlock);
  proc->prepareToPlay(kFs, promisedBlock);

  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("blk-ir", 1, 100, irFile, gear), nullptr);
  state.appendChild(lane, nullptr);
  proc->restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(*proc)) << irFile << " never finished loading";
  return proc;
}

// Left-channel output of `proc` fed `in` on both channels in `callbackBlock`
// frame callbacks (the last one partial if the length doesn't divide).
std::vector<float> renderLeft(TONE3000Processor& proc, const std::vector<float>& in,
                              int callbackBlock) {
  const int total = static_cast<int>(in.size());
  std::vector<float> out(in.size(), 0.0f);
  juce::AudioBuffer<float> buffer(2, callbackBlock);
  juce::MidiBuffer midi;
  for (int off = 0; off < total; off += callbackBlock) {
    const int frames = std::min(callbackBlock, total - off);
    juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 2, frames);
    view.copyFrom(0, 0, in.data() + off, frames);
    view.copyFrom(1, 0, in.data() + off, frames);
    proc.processBlock(view, midi);
    std::copy(view.getReadPointer(0), view.getReadPointer(0) + frames,
              out.begin() + off);
  }
  return out;
}

std::vector<float> renderLeft(juce::dsp::Convolution& convolver, const std::vector<float>& in) {
  std::vector<float> out(in.size());
  juce::AudioBuffer<float> buffer(2, kRealBlock);
  for (size_t off = 0; off < in.size(); off += kRealBlock) {
    buffer.copyFrom(0, 0, in.data() + off, kRealBlock);
    buffer.copyFrom(1, 0, in.data() + off, kRealBlock);
    juce::dsp::AudioBlock<float> block(buffer);
    convolver.process(juce::dsp::ProcessContextReplacing<float>(block));
    std::copy(buffer.getReadPointer(0), buffer.getReadPointer(0) + kRealBlock, out.begin() + off);
  }
  return out;
}

// Wall time to push `seconds` of audio through a one-IR-block chain in
// kRealBlock callbacks, after the host prepared it with `promisedBlock`.
double secondsToProcess(const char* irFile, const juce::String& gear, int promisedBlock,
                        double seconds) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, promisedBlock);
  proc.prepareToPlay(kFs, promisedBlock);

  juce::ValueTree state("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("blk-ir", 1, 100, irFile, gear), nullptr);
  state.appendChild(lane, nullptr);
  proc.restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(proc)) << irFile << " never finished loading";

  const auto noise = makeNoise(kRealBlock, 99, 0.25f);
  juce::AudioBuffer<float> buffer(2, kRealBlock);
  juce::MidiBuffer midi;
  auto pump = [&](int calls) {
    for (int i = 0; i < calls; ++i) {
      buffer.copyFrom(0, 0, noise.data(), kRealBlock);
      buffer.copyFrom(1, 0, noise.data(), kRealBlock);
      proc.processBlock(buffer, midi);
    }
  };

  pump(static_cast<int>(0.25 * kFs / kRealBlock));  // warm-up
  const auto start = std::chrono::steady_clock::now();
  pump(static_cast<int>(seconds * kFs / kRealBlock));
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;

  float peak = 0.0f;
  for (int ch = 0; ch < 2; ++ch)
    peak = std::max(peak, buffer.getMagnitude(ch, 0, kRealBlock));
  EXPECT_GT(peak, 1e-4f) << irFile << ": chain output is silent";
  return elapsed.count();
}

double fastestOf(int runs, const char* irFile, const juce::String& gear, int promisedBlock) {
  double best = 1e9;
  for (int i = 0; i < runs; ++i)
    best = std::min(best, secondsToProcess(irFile, gear, promisedBlock, 1.0));
  return best;
}

}  // namespace

TEST(IrBlockSizeTest, FailedSampleReadNeverInstallsAPartialKernel) {
  // JUCE's WAV reader zero-pads short files and returns true. Exercise an
  // actual read failure after a valid header and a usable first tap.
  struct FailingReader : juce::AudioFormatReader {
    explicit FailingReader(std::atomic<bool>& called)
        : AudioFormatReader(nullptr, "test"), readCalled(called) {
      sampleRate = kFs;
      lengthInSamples = 64;
      numChannels = 1;
    }
    bool readSamples(int* const* dest, int, int offset, juce::int64, int samples) override {
      readCalled.store(true);
      std::fill_n(dest[0] + offset, samples, 0);
      dest[0][offset] = 1 << 29;
      return false;
    }
    std::atomic<bool>& readCalled;
  };
  std::atomic<bool> called{false};
  ChainTestProcessor proc;
  proc.irReaderForTesting = std::make_unique<FailingReader>(called);
  juce::ValueTree snapshot("ChainSnapshot"), lane("ChainBlocks");
  lane.appendChild(makeIrBlockTree("cab", 1, 100), nullptr);
  snapshot.appendChild(lane, nullptr);
  proc.restoreFromTree(snapshot);
  const auto deadline = juce::Time::getMillisecondCounter() + 10000;
  while (static_cast<bool>(proc.getChainState(-1)["chain"][0]["modelLoading"]) &&
         juce::Time::getMillisecondCounter() < deadline)
    juce::Thread::sleep(5);
  const auto block = proc.getChainState(-1)["chain"][0];
  ASSERT_TRUE(called.load());
  EXPECT_TRUE(static_cast<bool>(block["loadFailed"]));
  EXPECT_FALSE(static_cast<bool>(block["loaded"]));
  EXPECT_FALSE(static_cast<bool>(block["modelLoading"]));
}

TEST(IrBlockSizeTest, IrCpuDoesNotScaleWithPromisedMaxBlockSize) {
  struct Ir {
    const char* file;
    const char* gear;
  };
  // Without (cab) and with (reverb) a tail.
  for (const Ir ir : {Ir{"cab-ir-test.wav", "cab"}, Ir{"reverb-ir-mono-test.wav", "space"}}) {
    const double honest = fastestOf(3, ir.file, ir.gear, kRealBlock);
    const double ardour = fastestOf(3, ir.file, ir.gear, 8192);
    EXPECT_LT(ardour, honest * 3.0)
        << ir.file << ": 64-sample callbacks took " << ardour << " s when the host promised 8192 vs "
        << honest << " s when it promised 64; convolvers are being sized from the promise again";
  }
}

TEST(IrBlockSizeTest, IrSoundIsIndependentOfPromisedAndDeliveredBlockSize) {
  // Reference: a host that promises 64 and delivers 64 (Reaper-style).
  // Against it: Ardour's 8192 promise with 64 delivered; hosts that deliver
  // several partitions per call; and a 1000 host, whose blocks straddle them
  // (the awkward case).
  //
  // Bound: -80 dB relative to peak. A real bug (a dropped chunk, a wrong
  // partition, a misaligned overlap) is at the 1e-1 level.
  struct Host {
    int promised;
    int delivered;
  };
  const Host reference{kRealBlock, kRealBlock};
  const Host others[] = {{8192, kRealBlock}, {512, 512}, {1000, 1000}, {8192, 8192}};

  const int total = 2 * static_cast<int>(kFs);
  const auto in = makeNoise(total, 2026, 0.25f);
  // Skip the block's install wet-fade and the normalization smoother.
  const size_t settled = 16384;

  for (const char* irFile : {"cab-ir-test.wav", "reverb-ir-mono-test.wav"}) {
    const juce::String gear = juce::String(irFile).startsWith("cab") ? "cab" : "space";
    auto refProc = makeIrProcessor(irFile, gear, reference.promised);
    const auto expected = renderLeft(*refProc, in, reference.delivered);

    float peak = 0.0f;
    for (size_t i = settled; i < expected.size(); ++i) {
      ASSERT_TRUE(std::isfinite(expected[i])) << irFile << ", reference sample " << i;
      peak = std::max(peak, std::abs(expected[i]));
    }
    ASSERT_GT(peak, 1e-3f) << irFile << ": reference render is silent";

    for (const Host host : others) {
      auto proc = makeIrProcessor(irFile, gear, host.promised);
      const auto actual = renderLeft(*proc, in, host.delivered);
      ASSERT_EQ(actual.size(), expected.size());

      float maxDiff = 0.0f;
      for (size_t i = settled; i < expected.size(); ++i) {
        ASSERT_TRUE(std::isfinite(actual[i])) << irFile << ", sample " << i;
        maxDiff = std::max(maxDiff, std::abs(actual[i] - expected[i]));
      }
      EXPECT_LT(maxDiff, peak * 1e-4f)
          << irFile << ": host promising " << host.promised << " and delivering "
          << host.delivered << " frames renders differently from 64/64 (max diff " << maxDiff
          << ", peak " << peak << ")";
    }
  }
}

TEST(IrBlockSizeTest, ReverbIrTailDoesNotSpikeOneCallback) {
  // With the tail on the audio thread its FFTs land in single callbacks: ~40
  // a second take over 10x the median, the worst ~65x (#246). On its own
  // thread a handful at most do. Counted, in the quietest of five passes,
  // because a shared CI runner stalls the odd callback whatever the code does:
  // the worst one there has come out 47x and 78x the median with nothing wrong.
  constexpr int kBlock = 64;
  auto proc = makeIrProcessor("reverb-ir-mono-test.wav", "space", kBlock);
  const auto noise = makeNoise(kBlock, 7, 0.25f);
  juce::AudioBuffer<float> buffer(2, kBlock);
  juce::MidiBuffer midi;
  std::vector<double> took(static_cast<size_t>(kFs) / kBlock);  // 1 s per pass
  auto spikes = std::ssize(took);
  std::vector<float> in, out;
  auto due = std::chrono::steady_clock::now();  // a host's pace: faster runs the tail inline
  for (int pass = 0; pass < 5; ++pass) {
    for (auto& t : took) {
      std::this_thread::sleep_until(due += std::chrono::microseconds(1333));
      buffer.copyFrom(0, 0, noise.data(), kBlock);
      buffer.copyFrom(1, 0, noise.data(), kBlock);
      const auto start = std::chrono::steady_clock::now();
      proc->processBlock(buffer, midi);
      t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      in.insert(in.end(), noise.begin(), noise.end());
      out.insert(out.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + kBlock);
    }
    std::nth_element(took.begin(), took.begin() + took.size() / 2, took.end());
    const double slow = 10.0 * took[took.size() / 2];
    spikes = std::min(spikes, std::count_if(took.begin(), took.end(),
                                            [slow](double t) { return t > slow; }));
  }
  EXPECT_LT(spikes, 15) << "of " << took.size() << " 64-frame callbacks, " << spikes
                        << " took over 10x the median";
  auto offline = makeIrProcessor("reverb-ir-mono-test.wav", "space", kBlock);
  offline->setNonRealtime(true);
  EXPECT_EQ(renderLeft(*offline, in, kBlock), out) << "the tail thread lost or moved samples";
}

namespace {

// The left channel a one-IR rig renders against what one
// juce::dsp::Convolution makes of the same file.
void expectRenderEqualsJuceConvolution(const char* irFile, bool expectLong) {
  auto in = makeNoise(2 * static_cast<int>(kFs), 2027, 0.25f);
  in.insert(in.begin(), static_cast<size_t>(kFs), 0.0f);
  // Leave gear unset so the real loader must classify the trimmed kernel.
  auto proc = makeIrProcessor(irFile, {}, kRealBlock);
  const auto block = proc->getChainState(-1)["chain"][0];
  ASSERT_TRUE(block.hasProperty("irLong"));
  EXPECT_EQ(static_cast<bool>(block["irLong"]), expectLong) << irFile;
  proc->parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  proc->setNonRealtime(true);
  const auto actual = renderLeft(*proc, in, kRealBlock);

  juce::dsp::Convolution convolver;
  convolver.loadImpulseResponse(testFile(irFile), juce::dsp::Convolution::Stereo::yes,
                                juce::dsp::Convolution::Trim::yes, 0,
                                juce::dsp::Convolution::Normalise::no);
  convolver.prepare({kFs, static_cast<juce::uint32>(kRealBlock), 2});
  auto expected = renderLeft(convolver, in);
  juce::dsp::IIR::Filter<float> dcBlocker(  // the processor's output stage
      juce::dsp::IIR::Coefficients<float>::makeFirstOrderHighPass(kFs, 5.0f));
  for (auto& sample : expected)
    sample = dcBlocker.processSample(sample);

  const size_t settled = static_cast<size_t>(kFs);
  double cross = 0.0, energy = 0.0;
  for (size_t i = settled; i < in.size(); ++i) {
    ASSERT_TRUE(std::isfinite(actual[i])) << irFile << ", sample " << i;
    ASSERT_TRUE(std::isfinite(expected[i])) << irFile << ", reference sample " << i;
    cross += double(actual[i]) * expected[i];
    energy += double(expected[i]) * expected[i];
  }
  ASSERT_GT(energy, 0.0) << irFile;
  const auto gain = static_cast<float>(cross / energy);
  ASSERT_TRUE(std::isfinite(gain)) << irFile;
  float peak = 0.0f, maxDiff = 0.0f;
  for (size_t i = settled; i < in.size(); ++i) {
    peak = std::max(peak, std::abs(actual[i]));
    maxDiff = std::max(maxDiff, std::abs(actual[i] - gain * expected[i]));
  }
  ASSERT_GT(peak, 1e-3f);
  EXPECT_LT(maxDiff, peak * 1e-4f) << irFile << " renders differently from one convolution";
}

}  // namespace

TEST(IrBlockSizeTest, IrRenderEqualsOneJuceConvolution) {
  expectRenderEqualsJuceConvolution("reverb-ir-stereo-test.wav", true);
  expectRenderEqualsJuceConvolution("cab-ir-test.wav", false);

  // The same cab labelled 44.1 kHz, so that it has to be resampled.
  juce::MemoryBlock wav;
  ASSERT_TRUE(testFile("cab-ir-test.wav").loadFileAsData(wav));
  constexpr int kSampleRateField = 24;
  ASSERT_EQ(juce::ByteOrder::littleEndianInt(static_cast<char*>(wav.getData()) + kSampleRateField),
            48000u);
  const auto rate = juce::ByteOrder::swapIfBigEndian(44100u);
  wav.copyFrom(&rate, kSampleRateField, sizeof(rate));
  const juce::TemporaryFile resampled("_44k.wav");
  ASSERT_TRUE(resampled.getFile().replaceWithData(wav.getData(), wav.getSize()));
  expectRenderEqualsJuceConvolution(resampled.getFile().getFullPathName().toRawUTF8(), false);
}

TEST(IrBlockSizeTest, ReverbTailSurvivesASplitDeviceBuffer) {
  // Hosts hand a device buffer over in pieces (#218): 1024 frames as 2 x 512, back to back.
  constexpr int kDevice = 1024, kPiece = 512;
  const auto in = makeNoise(2 * static_cast<int>(kFs) / kDevice * kDevice, 7, 0.25f);
  auto proc = makeIrProcessor("reverb-ir-mono-test.wav", "space", kDevice);
  std::vector<float> out;
  juce::AudioBuffer<float> buffer(2, kPiece);
  juce::MidiBuffer midi;
  auto due = std::chrono::steady_clock::now();
  for (size_t off = 0; off < in.size(); off += kPiece) {
    if (off % kDevice == 0)
      std::this_thread::sleep_until(due += std::chrono::microseconds(21333));
    buffer.copyFrom(0, 0, in.data() + off, kPiece);
    buffer.copyFrom(1, 0, in.data() + off, kPiece);
    proc->processBlock(buffer, midi);
    out.insert(out.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + kPiece);
  }
  auto offline = makeIrProcessor("reverb-ir-mono-test.wav", "space", kDevice);
  offline->setNonRealtime(true);
  EXPECT_TRUE(renderLeft(*offline, in, kPiece) == out) << "the tail thread lost or moved samples";
}
