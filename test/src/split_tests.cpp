// Frequency split tests
//
// The branch's split (setChainSplit in ProcessorChain.cpp; the split
// section of plugin/docs/chain-merge-spec.md): a Linkwitz-Riley crossover
// between the head and the two chains, the lows to the Left chain and the
// highs to the Right, summed back at unity where the chains meet. These pin
// the feature's contracts through the real processor:
//
//   - it is a routing of the branch: stereo mode on a branched rig only, one
//     undo step, saved with the rig (DAW state, presets), gone with the
//     branch, and a snapshot without it is the plain branch it always was,
//   - the parameters (splitFrequency, splitSlope) are host parameters with
//     fresh AU version hints, and presets carry them,
//   - with empty chains the bands sum back flat at every slope, merged or
//     not, across host rates and oversampling, and on a mono rig,
//   - each chain's blocks hear only their band; solo, balance and polarity
//     act per band where the chains meet,
//   - mono mode plays the whole signal through the Left path,
//   - frequency and slope automation, and turning the split on and off
//     under signal, never click,
//   - auto-align holds the split open and measures the chains, not the
//     bands, and multi-core scheduling stays bit-exact.
#include "chain_test_helpers.h"

#include <gtest/gtest.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <memory>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr int kBlock = 512;

using Blocks = std::vector<juce::ValueTree>;
using StereoOut = std::pair<std::vector<float>, std::vector<float>>;

// A rig branched at the input (the head one empty slot) with the given
// chains, as a bare ChainSnapshot: split as `split` (nullptr: no split
// property, like every snapshot written before the split existed), merged
// at the chain ends into `tail` when `merged`.
juce::ValueTree branchedRig(const Blocks& left, const Blocks& right, const char* split, bool merged,
                            const Blocks& tail = {}) {
  juce::ValueTree state("ChainSnapshot");
  state.setProperty("stereoEnabled", true, nullptr);
  state.setProperty("branched", true, nullptr);
  state.setProperty("branchSide", "left", nullptr);
  if (split != nullptr)
    state.setProperty("branchSplit", split, nullptr);
  state.appendChild(juce::ValueTree("HeadChainBlocks"), nullptr);
  const auto lane = [&](const char* name, const Blocks& blocks) {
    juce::ValueTree tree(name);
    for (const auto& b : blocks)
      tree.appendChild(b, nullptr);
    state.appendChild(tree, nullptr);
  };
  lane("ChainBlocks", left);
  lane("RightChainBlocks", right);
  if (merged) {
    state.setProperty("merged", true, nullptr);
    state.setProperty("mergeSide", "left", nullptr);
    lane("TailChainBlocks", tail);
  }
  return state;
}

struct RateConfig {
  double hostRate = kFs;
  bool oversample = false;  // 8x
};

void prepare(ChainTestProcessor& proc, const RateConfig& cfg = {}, int channels = 2) {
  proc.setPlayConfigDetails(channels, channels, cfg.hostRate, kBlock);
  if (cfg.oversample) {
    proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1.0f);
    proc.parameters.getParameter("osFactor")->setValueNotifyingHost(1.0f);  // index 2 = 8x
  }
  proc.prepareToPlay(cfg.hostRate, kBlock);
}

void load(ChainTestProcessor& proc, const juce::ValueTree& rig) {
  proc.restoreFromTree(rig);
  ASSERT_TRUE(waitForChainLoaded(proc)) << "blocks never finished loading from cache";
}

void setParam(TONE3000Processor& proc, const char* id, float normalized) {
  proc.parameters.getParameter(id)->setValueNotifyingHost(normalized);
}

void setDenormalised(TONE3000Processor& proc, const char* id, float value) {
  auto* p = proc.parameters.getParameter(id);
  p->setValueNotifyingHost(p->convertTo0to1(value));
}

float denormalised(TONE3000Processor& proc, const char* id) {
  auto* p = proc.parameters.getParameter(id);
  return p->convertFrom0to1(p->getValue());
}

// The slope parameter's choice index: 0, 1, 2 = 12, 24, 48 dB/oct.
void setSlope(TONE3000Processor& proc, int index) {
  setParam(proc, "splitSlope", static_cast<float>(index) / 2.0f);
}

juce::String splitOf(TONE3000Processor& proc) {
  const juce::var state = proc.getChainState(-1);
  return state["branch"].isObject() ? state["branch"]["split"].toString()
                                    : juce::String("(unbranched)");
}

// A test signal of several tones at once (the rig is linear: empty chains,
// or IRs), so one run measures every frequency.
constexpr double kTones[] = {60.0, 250.0, 1000.0, 5000.0};
std::vector<float> tones(int frames, double rate = kFs) {
  std::vector<float> x(static_cast<size_t>(frames), 0.0f);
  for (const double f : kTones) {
    const auto sine = makeSine(frames, f, 0.1f, rate);
    for (size_t i = 0; i < x.size(); ++i)
      x[i] += sine[i];
  }
  return x;
}

// The level of the tone at `freq` in `x` over the settled region (past the
// first second: restore fades, smoothers, filter states), in dB.
double toneDb(const std::vector<float>& x, double freq, double rate = kFs, size_t skip = 48000) {
  return db(goertzelPower(x.data() + skip, x.size() - skip, freq, rate));
}

float settledPeak(const std::vector<float>& x, size_t skip = 48000) {
  float peak = 0.0f;
  for (size_t i = skip; i < x.size(); ++i)
    peak = std::max(peak, std::abs(x[i]));
  return peak;
}

std::vector<float> processMono(TONE3000Processor& proc, const std::vector<float>& in) {
  std::vector<float> out(in.size(), 0.0f);
  juce::AudioBuffer<float> buffer(1, kBlock);
  juce::MidiBuffer midi;
  for (size_t off = 0; off + kBlock <= in.size(); off += kBlock) {
    buffer.copyFrom(0, 0, in.data() + off, kBlock);
    proc.processBlock(buffer, midi);
    std::copy(buffer.getReadPointer(0), buffer.getReadPointer(0) + kBlock,
              out.begin() + static_cast<std::ptrdiff_t>(off));
  }
  return out;
}

// Drives startAutoOffset to its terminal poll payload on silent input (the
// probe supplies its own stimulus). Empty var = never finished.
juce::var runProbe(TONE3000Processor& proc) {
  proc.startAutoOffset();
  juce::AudioBuffer<float> buffer(2, kBlock);
  juce::MidiBuffer midi;
  for (int block = 0; block < 400; ++block) {
    buffer.clear();
    proc.processBlock(buffer, midi);
    const juce::var poll = proc.pollAutoOffset();
    const juce::String state = poll["state"].toString();
    if (state == "done" || state == "timeout")
      return poll;
  }
  return {};
}

}  // namespace

// ---------------------------------------------------------------- routing rules

TEST(ChainSplitTest, NeedsABranchedRigInStereoMode) {
  ChainTestProcessor proc;
  EXPECT_FALSE(proc.setChainSplit("crossover"));  // mono mode, no branch

  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  EXPECT_FALSE(proc.setChainSplit("crossover")) << "no branch to split";
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  EXPECT_EQ(splitOf(proc), "full") << "a new branch feeds both chains the whole signal";

  EXPECT_FALSE(proc.setChainSplit("bands")) << "an unknown mode";
  EXPECT_FALSE(proc.setChainSplit("full")) << "already the plain branch";
  EXPECT_TRUE(proc.setChainSplit("crossover"));
  EXPECT_EQ(splitOf(proc), "crossover");
  EXPECT_FALSE(proc.setChainSplit("crossover")) << "already split";

  // Mono mode keeps the split (dormant: the Left path plays the whole
  // signal) and does not change routing.
  proc.setStereoMode(false);
  EXPECT_EQ(splitOf(proc), "crossover");
  EXPECT_FALSE(proc.setChainSplit("full"));
  proc.setStereoMode(true);
  EXPECT_EQ(splitOf(proc), "crossover");

  // Swapping the chains leaves the split alone: the Left chain still gets
  // the lows (now through the other blocks).
  ASSERT_TRUE(proc.swapChains());
  EXPECT_EQ(splitOf(proc), "crossover");
  EXPECT_TRUE(proc.setChainSplit("full"));
}

TEST(ChainSplitTest, BrowserKeepsTheHighBandAcrossAMonoRoundTrip) {
  ChainTestProcessor proc;
  proc.restoreFromTree(branchedRig({makeIrBlockTree("low", 1, 10)}, {makeIrBlockTree("high", 2, 20)},
                                   "crossover", true));
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.setActiveEditChain("right");  // Add to high band, no explicit slot before the merge
  proc.setStereoMode(false);
  EXPECT_EQ(proc.getChainState(-1)["activeSide"].toString(), "left");
  proc.setStereoMode(true);
  EXPECT_EQ(proc.getChainState(-1)["activeSide"].toString(), "right");

  const auto tone = juce::String(R"({"id":3,"title":"Cab","format":"ir","models":[{"id":30,"name":"IR","model_url":)") +
                    juce::JSON::toString(juce::var(juce::URL(testFile("cab-ir-test-2.wav")).toString(false))) + "}]}";
  ASSERT_TRUE(proc.beginAudition(tone, {}));
  const auto audition = proc.getChainState(-1);
  const auto id = audition["auditionBlockId"].toString().toStdString();
  ASSERT_FALSE(id.empty());
  EXPECT_EQ(laneOf(audition, "chainRight"), (LaneIds{"high", id}));
  ASSERT_TRUE(proc.cancelAudition());
  const auto placed = proc.loadTone(tone, {});
  ASSERT_FALSE(placed.empty());
  const auto after = proc.getChainState(-1);
  EXPECT_EQ(laneOf(after, "chain"), LaneIds{"low"});
  EXPECT_EQ(laneOf(after, "chainRight"), (LaneIds{"high", placed}));
}

TEST(ChainSplitTest, IsOneUndoStepAndTravelsWithTheRig) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.setChainSplit("crossover"));

  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(splitOf(proc), "full");
  ASSERT_TRUE(proc.redoChain());
  EXPECT_EQ(splitOf(proc), "crossover");

  // DAW state: the split comes back with the rig.
  {
    juce::MemoryBlock saved;
    proc.getStateInformation(saved);
    const auto tree = juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                                     saved.getSize() - 4);
    EXPECT_EQ(static_cast<int>(tree["schemaVersion"]), 2);
    ChainTestProcessor restored;
    restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    EXPECT_EQ(splitOf(restored), "crossover");
  }

  // Removing the branch takes the split with it; undo brings both back; a
  // branch made again later starts plain.
  ASSERT_TRUE(proc.clearChainBranch());
  EXPECT_EQ(splitOf(proc), "(unbranched)");
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(splitOf(proc), "crossover");
  ASSERT_TRUE(proc.redoChain());
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  EXPECT_EQ(splitOf(proc), "full");
}

TEST(ChainSplitTest, SnapshotsWithoutASplitAreThePlainBranch) {
  // Every snapshot written before the split existed: no branchSplit.
  {
    ChainTestProcessor proc;
    proc.restoreFromTree(branchedRig({}, {}, nullptr, true));
    EXPECT_EQ(splitOf(proc), "full");
    // A plain branch saves exactly as before: no new property.
    juce::MemoryBlock saved;
    proc.getStateInformation(saved);
    const auto tree = juce::ValueTree::readFromData(static_cast<const char*>(saved.getData()) + 4,
                                                    saved.getSize() - 4);
    ASSERT_TRUE(tree.isValid());
    EXPECT_EQ(static_cast<int>(tree["schemaVersion"]), 1);
    EXPECT_FALSE(tree.getChildWithName("ChainSnapshot").hasProperty("branchSplit"));
    EXPECT_TRUE(static_cast<bool>(tree.getChildWithName("ChainSnapshot").getProperty("branched")));
  }
  // A mode this build does not know (a later one's): the plain branch.
  {
    ChainTestProcessor proc;
    proc.restoreFromTree(branchedRig({}, {}, "three-way", true));
    EXPECT_EQ(splitOf(proc), "full");
  }
  // A split without a branch (hand-edited): nothing to split.
  {
    auto rig = branchedRig({}, {}, "crossover", false);
    rig.removeProperty("branched", nullptr);
    ChainTestProcessor proc;
    proc.restoreFromTree(rig);
    EXPECT_EQ(splitOf(proc), "(unbranched)");
  }
}

TEST(ChainSplitTest, ParametersHaveFreshHintsRangesAndDefaults) {
  TONE3000Processor proc;
  auto* frequency = proc.parameters.getParameter("splitFrequency");
  auto* slope =
      dynamic_cast<juce::AudioParameterChoice*>(proc.parameters.getParameter("splitSlope"));
  ASSERT_NE(frequency, nullptr);
  ASSERT_NE(slope, nullptr);
  EXPECT_FLOAT_EQ(frequency->convertFrom0to1(0.0f), 40.0f);
  EXPECT_FLOAT_EQ(frequency->convertFrom0to1(1.0f), 8000.0f);
  EXPECT_NEAR(denormalised(proc, "splitFrequency"), 250.0f, 0.01f);
  EXPECT_NEAR(frequency->convertTo0to1(250.0f), std::log(250.0 / 40.0) / std::log(200.0), 1e-5)
      << "the UI's knob scale (KnobScale.h, splitHz) mirrors this log map";
  // An imported preset's out-of-range frequency lands on the nearest end,
  // never a NaN.
  EXPECT_EQ(frequency->convertTo0to1(0.0f), 0.0f);
  EXPECT_EQ(frequency->convertTo0to1(-100.0f), 0.0f);
  EXPECT_EQ(frequency->convertTo0to1(std::nanf("")), 0.0f);
  EXPECT_EQ(frequency->convertTo0to1(20000.0f), 1.0f);
  EXPECT_EQ(slope->getIndex(), 1);
  EXPECT_EQ(slope->choices, (juce::StringArray{"12 dB/oct", "24 dB/oct", "48 dB/oct"}));
  EXPECT_TRUE(frequency->isAutomatable());
  EXPECT_TRUE(slope->isAutomatable());

  // AU keys parameter identity on the version hint: the new ones are fresh,
  // and no two parameters share one.
  EXPECT_EQ(frequency->getVersionHint(), 45);
  EXPECT_EQ(slope->getVersionHint(), 46);
  std::set<int> hints;
  for (auto* p : proc.juce::AudioProcessor::getParameters())
    EXPECT_TRUE(hints.insert(p->getVersionHint()).second)
        << "version hint " << p->getVersionHint() << " reused";
}

TEST(ChainSplitTest, PresetsCarryTheSplitAndItsParameters) {
  const juce::File tmp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("t3k-split-tests-" + juce::Uuid().toString());
  tmp.createDirectory();
  {
    ChainTestProcessor proc;
    proc.setPresetStoreForTesting(tmp);
    seedStereoChains(proc, {"blk-a"}, {"blk-r"});
    ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
    ASSERT_TRUE(proc.setChainSplit("crossover"));
    setDenormalised(proc, "splitFrequency", 800.0f);
    setSlope(proc, 2);
    const juce::var saved = proc.savePreset("Split");
    ASSERT_TRUE(saved.isObject());

    ASSERT_TRUE(proc.setChainSplit("full"));
    setDenormalised(proc, "splitFrequency", 100.0f);
    setSlope(proc, 0);
    ASSERT_TRUE(proc.loadPreset(saved["id"].toString()));
    EXPECT_EQ(splitOf(proc), "crossover");
    EXPECT_NEAR(denormalised(proc, "splitFrequency"), 800.0f, 0.5f);
    auto* slope =
        dynamic_cast<juce::AudioParameterChoice*>(proc.parameters.getParameter("splitSlope"));
    ASSERT_NE(slope, nullptr);
    EXPECT_EQ(slope->getIndex(), 2);
  }
  tmp.deleteRecursively();
}

// ---------------------------------------------------------------- audio

// The anchor: nothing in the chains, so the rig's output is the split's
// two bands summed back. That is the allpass of the crossover: every tone
// at the level it went in, at every slope, merged or not (an unmerged split
// sums back at the end of the chains), across host rates and oversampling.
// The reference is the same rig with the plain branch, which passes the
// input through untouched.
TEST(ChainSplitTest, BandsSumBackFlat) {
  for (const auto& cfg :
       {RateConfig{48000.0, false}, RateConfig{48000.0, true}, RateConfig{44100.0, false}}) {
    // The tones at the host's own rate, so they land on the bins measured.
    const auto in = tones(240 * kBlock, cfg.hostRate);
    for (const bool merged : {false, true}) {
      ChainTestProcessor plainProc;
      prepare(plainProc, cfg);
      load(plainProc, branchedRig({}, {}, "full", merged));
      const auto plain = processStereo(plainProc, in);
      for (int slope = 0; slope < 3; ++slope) {
        SCOPED_TRACE(::testing::Message()
                     << cfg.hostRate << " Hz, oversampling " << (cfg.oversample ? "8x" : "off")
                     << (merged ? ", merged" : ", unmerged") << ", slope " << slope);
        ChainTestProcessor proc;
        prepare(proc, cfg);
        setSlope(proc, slope);
        load(proc, branchedRig({}, {}, "crossover", merged));
        const auto out = processStereo(proc, in);
        ASSERT_GT(settledPeak(out.first), 0.1f);
        for (const double f : kTones)
          EXPECT_NEAR(toneDb(out.first, f, cfg.hostRate), toneDb(plain.first, f, cfg.hostRate),
                      0.05)
              << f << " Hz";
        // The bands are one signal again: the same on both channels.
        EXPECT_LT(settledMaxChannelDiff(out.first, out.second), 1e-6f);
      }
    }
  }
}

TEST(ChainSplitTest, BandsSumBackFlatOnAMonoRig) {
  // A mono host track: the Right chain runs on the scratch channel and the
  // bands sum back onto the one output, at unity (the ½ fold of two chains
  // would lose 6 dB here). The reference is the plain branch on the same
  // track: two identical chains folded back to the input (and through the
  // same output stages, the DC blocker among them).
  const auto in = tones(240 * kBlock);
  const auto run = [&](const char* split) {
    ChainTestProcessor proc;
    prepare(proc, {}, 1);
    load(proc, branchedRig({}, {}, split, false));
    EXPECT_FALSE(static_cast<bool>(proc.getChainState(-1)["stereoOutput"]));
    return processMono(proc, in);
  };
  const auto plain = run("full");
  const auto out = run("crossover");
  for (const double f : kTones)
    EXPECT_NEAR(toneDb(out, f), toneDb(plain, f), 0.05) << f << " Hz";
}

TEST(ChainSplitTest, EachChainHearsOnlyItsBand) {
  // A cab in the Right chain only, a 60 Hz and a 4 kHz tone, split at
  // 250 Hz. The 60 Hz tone takes the Left chain's empty path and comes out
  // as it went in (the cab hears it some 50 dB down); the 4 kHz tone comes
  // out as the cab alone plays it.
  std::vector<float> in = makeSine(240 * kBlock, 60.0, 0.2f);
  const auto top = makeSine(240 * kBlock, 4000.0, 0.2f);
  for (size_t i = 0; i < in.size(); ++i)
    in[i] += top[i];

  juce::ValueTree cabAlone("ChainSnapshot");
  cabAlone.setProperty("stereoEnabled", false, nullptr);
  juce::ValueTree chain("ChainBlocks");
  chain.appendChild(makeIrBlockTree("blk-cab", 1, 100), nullptr);
  cabAlone.appendChild(chain, nullptr);

  const auto run = [&](const juce::ValueTree& rig) {
    ChainTestProcessor proc;
    prepare(proc);
    load(proc, rig);
    return processStereo(proc, in).first;
  };
  const auto reference = run(cabAlone);
  const auto split = run(branchedRig({}, {makeIrBlockTree("blk-cab", 1, 100)}, "crossover", true));
  EXPECT_NEAR(toneDb(split, 60.0), toneDb(in, 60.0), 0.3);
  EXPECT_NEAR(toneDb(split, 4000.0), toneDb(reference, 4000.0), 0.3);
  // The cab would have changed the 60 Hz tone (its -18 dB pad alone does).
  EXPECT_LT(toneDb(reference, 60.0), toneDb(in, 60.0) - 3.0);
}

TEST(ChainSplitTest, SoloBalanceAndPolarityActPerBand) {
  // 24 dB/oct at 250 Hz: 30 Hz and 8 kHz sit deep inside their bands.
  std::vector<float> in = makeSine(240 * kBlock, 30.0, 0.2f);
  const auto high = makeSine(240 * kBlock, 8000.0, 0.2f);
  for (size_t i = 0; i < in.size(); ++i)
    in[i] += high[i];
  const auto run = [&](const char* param, float value) {
    ChainTestProcessor proc;
    prepare(proc);
    if (param != nullptr)
      setParam(proc, param, value);
    load(proc, branchedRig({}, {}, "crossover", true));
    return processStereo(proc, in).first;
  };
  // The reference is the split rig as it is: both bands at unity, through
  // the same output stages (the DC blocker alone takes 0.1 dB off 30 Hz).
  const auto both = run(nullptr, 0.0f);
  const double lowIn = toneDb(both, 30.0), highIn = toneDb(both, 8000.0);
  EXPECT_NEAR(lowIn, toneDb(in, 30.0), 0.2);
  EXPECT_NEAR(highIn, toneDb(in, 8000.0), 0.05);

  const auto soloLow = run("chainSoloLeft", 1.0f);
  EXPECT_NEAR(toneDb(soloLow, 30.0), lowIn, 0.1);
  EXPECT_LT(toneDb(soloLow, 8000.0), highIn - 60.0);
  const auto soloHigh = run("chainSoloRight", 1.0f);
  EXPECT_LT(toneDb(soloHigh, 30.0), highIn - 60.0);
  EXPECT_NEAR(toneDb(soloHigh, 8000.0), highIn, 0.1);
  // Balance hard right: the low band -12 dB, the high band +12 dB.
  const auto tilted = run("outputBalance", 1.0f);
  EXPECT_NEAR(toneDb(tilted, 30.0), lowIn - 12.0, 0.1);
  EXPECT_NEAR(toneDb(tilted, 8000.0), highIn + 12.0, 0.1);
  // A flipped band, far from the crossover, is just that band inverted:
  // both tones keep their level.
  const auto flipped = run("chainInvertRight", 1.0f);
  EXPECT_NEAR(toneDb(flipped, 30.0), lowIn, 0.1);
  EXPECT_NEAR(toneDb(flipped, 8000.0), highIn, 0.1);
}

TEST(ChainSplitTest, UnmergedSplitHandsSoloToTheImageMatrixBeforeUnmuting) {
  ChainTestProcessor proc;
  prepare(proc);
  load(proc, branchedRig({}, {}, "crossover", false));
  setParam(proc, "chainSoloLeft", 1.0f);
  setParam(proc, "gateEnabled", 0.0f);
  processStereo(proc, std::vector<float>(12 * kBlock));
  letAudioGoIdle();
  ASSERT_TRUE(proc.setChainSplit("full"));
  const auto signal = makeSine(4 * kBlock, 3000.0, 0.4f);
  const auto after = processStereo(proc, signal, 64);
  EXPECT_GT(settledPeak(after.first, kBlock), 0.2f);
  EXPECT_LT(settledPeak(after.second, 0), 1.0e-5f);

  // An ordinary solo toggle still glides on the live bus.
  setParam(proc, "chainSoloLeft", 0.0f);
  const auto released = processStereo(proc, signal, 64).second;
  EXPECT_LT(settledPeak({released.begin(), released.begin() + 64}, 0), 0.04f);
  EXPECT_GT(settledPeak(released, 2 * kBlock), 0.3f);
}

TEST(ChainSplitTest, SwitchingToBandSumLetsBothFullRangeCabResponsesDecay) {
  // At 250 Hz each 512-frame buffer advances the sine by 2/3 of a
  // cycle. Exercise all three phases without relying on pump timing.
  for (int phase = 0; phase < 3; ++phase) {
    SCOPED_TRACE(phase);
    ChainTestProcessor proc;
    prepare(proc);
    load(proc, branchedRig({makeIrBlockTree("blk-l", 1, 100)}, {makeIrBlockTree("blk-r", 2, 101)},
                           "full", true));
    setSlope(proc, 0);
    setDenormalised(proc, "splitFrequency", 80.0f);
    const int boundary = (102 + phase) * kBlock;
    const auto tone = makeSine(boundary + 12 * kBlock, 250.0, 0.4f);
    const auto before = processStereo(proc, {tone.begin(), tone.begin() + boundary}).first;
    const float steady = settledPeak(before, 90 * kBlock);
    ASSERT_GT(steady, 0.01f);
    letAudioGoIdle();
    ASSERT_TRUE(proc.setChainSplit("crossover"));
    const auto after = processStereo(proc, {tone.begin() + boundary, tone.end()}).first;
    EXPECT_LE(settledPeak(after, 0), steady * 1.05f + 1e-4f);
  }
}

namespace {

// An early tap keeps the loader from trimming the delay.
void writeReflection(juce::MemoryBlock& wav, int delay) {
  wav.reset();
  juce::AudioBuffer<float> ir(1, delay + 1);
  ir.clear();
  ir.setSample(0, 0, 0.1f);
  ir.setSample(0, delay, 0.8f);
  juce::WavAudioFormat format;
  std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::MemoryOutputStream>(wav, false);
  auto writer = format.createWriterFor(
      out, juce::AudioFormatWriterOptions().withSampleRate(kFs).withNumChannels(1).withBitsPerSample(32));
  ASSERT_NE(writer, nullptr);
  ASSERT_TRUE(writer->writeFromAudioSampleBuffer(ir, 0, ir.getNumSamples()));
}

}  // namespace

TEST(ChainSplitTest, BandSumNeverDoublesAFullRangeReflection) {
  int delay = 8 * kBlock;
  juce::MemoryBlock wav;
  writeReflection(wav, delay);
  const auto reflection = [&](const char* id, int toneId, const char* gear) {
    auto block = makeIrBlockTree(id, toneId, 100 + toneId, "cab-ir-test.wav", gear);
    block.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(wav), nullptr);
    return block;
  };
  const auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-split-echo-" + juce::Uuid().toString());
  ASSERT_TRUE(tmp.createDirectory().wasOk());
  const juce::ScopeGuard cleanup{[&] { tmp.deleteRecursively(); }};
  enum class Change { Button, Preset, Stereo, SameSplit };
  enum class Echo { Cleared, BeforeSplit, AfterMerge };
  const auto check = [&](Change change, const juce::ValueTree& rig, Echo echo) {
    ChainTestProcessor proc;
    proc.setPresetStoreForTesting(tmp);
    prepare(proc);
    load(proc, rig);
    setParam(proc, "gateEnabled", 0.0f);
    juce::String preset;
    if (change == Change::Preset || change == Change::SameSplit) {
      preset = proc.savePreset("Bands")["id"].toString();
      ASSERT_TRUE(preset.isNotEmpty());
    }
    if (change == Change::Stereo) {
      proc.setStereoMode(false);
    } else if (change != Change::SameSplit) {
      ASSERT_TRUE(proc.setChainSplit("full"));
    }

    // Measure the actual late peak through this rig, including cab padding.
    const std::vector<float> silence(2 * delay);
    std::vector<float> impulse(kBlock);
    impulse[0] = 0.5f;
    processStereo(proc, silence);
    processStereo(proc, impulse);
    const float reference = settledPeak(processStereo(proc, silence).first, delay / 2);
    ASSERT_GT(reference, 0.001f);

    // No new audio enters the split. Replaying both full-range responses
    // under the unity sum would give twice the reference (+6 dB).
    processStereo(proc, impulse);
    letAudioGoIdle();
    if (change == Change::Stereo) {
      proc.setStereoMode(true);
    } else if (preset.isNotEmpty()) {
      ASSERT_TRUE(proc.loadPreset(preset));
    } else {
      ASSERT_TRUE(proc.setChainSplit("crossover"));
    }
    ASSERT_TRUE(waitForChainLoaded(proc));
    ASSERT_EQ(splitOf(proc), "crossover");
    const auto after = processStereo(proc, silence);
    // A fresh impulse must still reach the loaded engines. Measure it
    // through the split too, as the allpass can reshape a transient.
    processStereo(proc, impulse);
    const float fresh = settledPeak(processStereo(proc, silence).first, delay / 2);
    EXPECT_GT(fresh, 0.5f * reference);
    // History retained after the merge already passed through the old
    // routing. Only a reflection in the head sees the new allpass.
    const float expected = echo == Echo::Cleared ? 0.0f : echo == Echo::AfterMerge ? reference : fresh;
    for (const auto* channel : {&after.first, &after.second})
      EXPECT_NEAR(settledPeak(*channel, delay / 2), expected, 0.01f * reference);
  };
  for (const char* gear : {"cab", "space"}) {
    SCOPED_TRACE(gear);
    const auto bands = branchedRig({reflection("blk-l", 1, gear)}, {reflection("blk-r", 2, gear)},
                                   "crossover", true);
    for (auto change : {Change::Button, Change::Preset, Change::Stereo, Change::SameSplit}) {
      SCOPED_TRACE(static_cast<int>(change));
      check(change, bands, change == Change::SameSplit ? Echo::AfterMerge : Echo::Cleared);
    }
  }
  // Shared reverbs are never doubled and must keep ringing.
  auto head = branchedRig({}, {}, "crossover", true);
  head.getChildWithName("HeadChainBlocks").appendChild(reflection("head", 3, "space"), nullptr);
  check(Change::Button, head, Echo::BeforeSplit);
  check(Change::Button, branchedRig({}, {}, "crossover", true, {reflection("tail", 3, "space")}),
        Echo::AfterMerge);

  // Cross the one-second threshold so the late tap goes through IrTail.
  delay = 100 * kBlock;
  writeReflection(wav, delay);
  check(Change::Button, branchedRig({reflection("left", 1, "space")}, {reflection("right", 2, "space")},
                                    "crossover", true), Echo::Cleared);

  // A reused IR can also leave the dormant Right lane for a shared lane.
  // After a long mono passage its old reflection must never play again.
  ChainTestProcessor proc;
  proc.setPresetStoreForTesting(tmp);
  prepare(proc);
  auto move = branchedRig({}, {}, "crossover", true);
  move.getChildWithName("HeadChainBlocks").appendChild(reflection("return", 3, "space"), nullptr);
  load(proc, move);
  setParam(proc, "gateEnabled", 0.0f);
  const auto saved = proc.savePreset("Return in head")["id"].toString();
  ASSERT_TRUE(saved.isNotEmpty());
  load(proc, branchedRig({}, {reflection("return", 3, "space")}, "full", true));
  const std::vector<float> quiet(2 * delay);
  std::vector<float> pulse(kBlock);
  pulse[0] = 0.5f;
  processStereo(proc, quiet);
  processStereo(proc, pulse);
  letAudioGoIdle();
  proc.setStereoMode(false);
  processStereo(proc, quiet);
  letAudioGoIdle();
  ASSERT_TRUE(proc.loadPreset(saved));
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto resumed = processStereo(proc, quiet);
  processStereo(proc, pulse);
  const auto fresh = settledPeak(processStereo(proc, quiet).first, delay / 2);
  ASSERT_GT(fresh, 0.001f);
  for (const auto* channel : {&resumed.first, &resumed.second})
    EXPECT_LT(settledPeak(*channel, 0), 0.01f * fresh);
}

TEST(ChainSplitTest, MutedSpliceBetweenCallbacksDiscardsInFlightRetune) {
  ChainTestProcessor proc;
  prepare(proc);
  load(proc, branchedRig({}, {}, "crossover", true));
  setParam(proc, "chainSoloLeft", 1.0f);
  setDenormalised(proc, "splitFrequency", 6000.0f);
  const auto tone = makeSine(12 * kBlock, 3000.0, 0.4f);
  EXPECT_GT(settledPeak(processStereo(proc, tone).first, 8 * kBlock), 0.3f);

  // The host suspends callbacks mid-retune. Two edits land with no audio
  // block to observe either the mute request or the full-range routing.
  setDenormalised(proc, "splitFrequency", 1800.0f);
  processStereo(proc, makeSine(kBlock, 3000.0, 0.4f));
  letAudioGoIdle();
  ASSERT_TRUE(proc.setChainSplit("full"));
  setDenormalised(proc, "splitFrequency", 100.0f);
  ASSERT_TRUE(proc.setChainSplit("crossover"));
  const auto resumed = processStereo(proc, tone).first;
  EXPECT_LT(settledPeak(resumed, kBlock), 0.01f);
}

TEST(ChainSplitTest, AHeldMuteFeedsTheTailTheSameBands) {
  // The tail's reverb survives a splice and keeps recording under the mute,
  // so what the crossover feeds it there is heard after the release. A late
  // reflection plays it back.
  constexpr int hop = 64, delay = 40 * kBlock, held = 8 * kBlock;
  juce::MemoryBlock wav;
  writeReflection(wav, delay);
  const auto rig = [&](const Blocks& left) {
    auto tail = makeIrBlockTree("tail", 3, 103, "cab-ir-test.wav", "space");
    tail.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(wav), nullptr);
    return branchedRig(left, {}, "crossover", true, {tail});
  };
  // A low note, far below the crossover: the high band is almost silent, and
  // a filter that restarts is not.
  const auto note = makeSine(120 * kBlock + held, 82.5, 0.25f);
  const std::vector<float> before(note.begin(), note.end() - held), under(note.end() - held, note.end());

  const auto echo = [&](bool splice) {
    ChainTestProcessor proc;
    prepare(proc);
    load(proc, rig({}));
    setParam(proc, "gateEnabled", 0.0f);
    setParam(proc, "chainSoloRight", 1.0f);
    processStereo(proc, before);
    if (splice) {
      letAudioGoIdle();
      // A block that has to load holds the mute. It sits in the silent chain.
      proc.restoreFromTree(rig({makeIrBlockTree("new", 1, 101)}));
      const auto deadline = juce::Time::getMillisecondCounter() + 10000;
      while (!static_cast<bool>(proc.getChainState(-1)["chain"][0]["loaded"]) &&
             juce::Time::getMillisecondCounter() < deadline)
        juce::Thread::sleep(1);
    }
    processStereo(proc, under, hop);
    EXPECT_EQ(proc.isChainEditFadeHeld(), splice);
    EXPECT_TRUE(waitForChainLoaded(proc));
    const auto out = processStereo(proc, std::vector<float>(2 * delay)).second;
    // The reflection of what was fed under the mute, away from both edges.
    return settledPeak({out.begin() + delay - held + 2 * kBlock, out.begin() + delay - kBlock}, 0);
  };
  const float steady = echo(false);
  ASSERT_GT(steady, 1.0e-4f);
  EXPECT_NEAR(echo(true), steady, 0.2f * steady);
}

TEST(ChainSplitTest, MonoModePlaysTheWholeSignal) {
  // Mono mode plays Head -> Left -> Tail. With the split dormant there, the
  // Left chain gets every frequency, not just the lows: an 8 kHz tone the
  // low band would drop comes through. (The Left chain soloed, so in stereo
  // mode only the low band could be heard.)
  const auto in = makeSine(240 * kBlock, 8000.0, 0.25f);
  ChainTestProcessor proc;
  prepare(proc);
  setParam(proc, "chainSoloLeft", 1.0f);
  load(proc, branchedRig({}, {}, "crossover", true));
  EXPECT_LT(toneDb(processStereo(proc, in).first, 8000.0), toneDb(in, 8000.0) - 60.0);

  letAudioGoIdle();
  proc.setStereoMode(false);
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_NEAR(toneDb(processStereo(proc, in).first, 8000.0), toneDb(in, 8000.0), 0.05);
  EXPECT_EQ(splitOf(proc), "crossover") << "mono mode keeps the split for stereo mode";
}

// Moving the frequency and the slope (automation) glides; turning the split
// on and off reroutes the chains under the chain-edit mute. The output may
// dip but never jumps, measured as the largest sample-to-sample step against
// the steady signal's own. The two chains hold the same cab, so wherever the
// tone falls between the bands it leaves at one level (the bands sum to an
// allpass): any jump would be a click, not a level change.
TEST(ChainSplitTest, AutomationAndSwitchingUnderSignalNeverClick) {
  ChainTestProcessor proc;
  prepare(proc);
  load(proc, branchedRig({makeIrBlockTree("blk-l", 1, 100)}, {makeIrBlockTree("blk-r", 2, 101)},
                         "crossover", true));

  std::atomic<bool> stop{false};
  std::atomic<float> maxStep{0.0f}, maxPeak{0.0f};
  std::atomic<int> rendered{0};
  std::thread pump([&] {
    const int loopFrames = 93 * kBlock;  // 248 whole 250 Hz cycles: seamless loop
    const auto sine = makeSine(loopFrames, 250.0, 0.4f);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    int offset = 0;
    float last[2] = {0.0f, 0.0f};
    while (!stop.load()) {
      buffer.copyFrom(0, 0, sine.data() + offset, kBlock);
      buffer.copyFrom(1, 0, sine.data() + offset, kBlock);
      offset = (offset + kBlock) % loopFrames;
      proc.processBlock(buffer, midi);
      float step = maxStep.load(), peak = maxPeak.load();
      for (int ch = 0; ch < 2; ++ch) {
        const float* x = buffer.getReadPointer(ch);
        for (int i = 0; i < kBlock; ++i) {
          step = std::max(step, std::abs(x[i] - last[ch]));
          peak = std::max(peak, std::abs(x[i]));
          last[ch] = x[i];
        }
      }
      maxStep.store(step);
      maxPeak.store(peak);
      rendered.fetch_add(1);
      juce::Thread::sleep(1);  // ~10x real-time, so the fades' wall-clock handshake sees live audio
    }
  });
  // However the test leaves (a failed ASSERT included), the pump stops and
  // is joined first.
  const juce::ScopeGuard joinPump{[&] {
    stop.store(true);
    if (pump.joinable())
      pump.join();
  }};
  // Waits for `blocks` more rendered blocks: audio time, not wall time.
  const auto waitBlocks = [&](int blocks) {
    const int target = rendered.load() + blocks;
    const auto deadline = juce::Time::getMillisecondCounter() + 30000;
    while (rendered.load() < target && juce::Time::getMillisecondCounter() < deadline)
      juce::Thread::sleep(1);
    return rendered.load() >= target;
  };

  ASSERT_TRUE(waitBlocks(200));  // 2 s of audio: past the restore fade-in
  maxStep.store(0.0f);
  maxPeak.store(0.0f);
  ASSERT_TRUE(waitBlocks(100));
  const float steadyStep = maxStep.load(), steadyPeak = maxPeak.load();
  ASSERT_GT(steadyStep, 1e-5f) << "the rig should be audibly processing";

  // Each move gets 30 blocks (320 ms of audio): the 50 ms glide and the
  // 30 ms slope fade are long done.
  setDenormalised(proc, "splitFrequency", 2000.0f);
  ASSERT_TRUE(waitBlocks(30));
  setDenormalised(proc, "splitFrequency", 80.0f);
  ASSERT_TRUE(waitBlocks(30));
  setSlope(proc, 2);
  ASSERT_TRUE(waitBlocks(30));
  setSlope(proc, 0);
  ASSERT_TRUE(waitBlocks(30));
  EXPECT_TRUE(proc.setChainSplit("full"));
  ASSERT_TRUE(waitBlocks(50));
  EXPECT_TRUE(proc.setChainSplit("crossover"));
  ASSERT_TRUE(waitBlocks(50));

  EXPECT_LE(maxStep.load(), steadyStep * 1.5f + 1e-4f) << "a split move stepped the waveform";
  // Nor swells: the merge point changes law with the split (band sum ↔
  // stereo bus) under the mute, never gliding through both bands whole on
  // both sides.
  EXPECT_LE(maxPeak.load(), steadyPeak * 1.05f + 1e-4f) << "a split move swelled the level";
}

// Two genuinely different chains (the rig the merge tests probe). Split or
// not, the probe must see the two chains whole, so it reports the same lag:
// the split is held open while it runs. Measuring the bands instead would
// correlate a low band with a high band and find nothing.
TEST(ChainSplitTest, AutoAlignMeasuresTheChainsNotTheBands) {
  const auto rig = [](const char* split) {
    return branchedRig({makeNamBlockTree("amp-l", 1, 100, "a2-amp-cab-test.nam")},
                       {makeNamBlockTree("amp-r", 2, 101, "a2-am-test-2.nam"),
                        makeIrBlockTree("cab-r", 3, 102, "cab-ir-test-2.wav")},
                       split, true);
  };
  ChainTestProcessor plain;
  prepare(plain);
  load(plain, rig("full"));
  const juce::var expected = runProbe(plain);
  ASSERT_EQ(expected["state"].toString(), "done") << juce::JSON::toString(expected).toStdString();

  ChainTestProcessor proc;
  prepare(proc);
  load(proc, rig("crossover"));
  const juce::var measured = runProbe(proc);
  ASSERT_EQ(measured["state"].toString(), "done") << juce::JSON::toString(measured).toStdString();
  EXPECT_NEAR(static_cast<double>(measured["matchedMs"]),
              static_cast<double>(expected["matchedMs"]), 0.1 * 1000.0 / kFs);
  EXPECT_EQ(static_cast<bool>(measured["polarityFlipped"]),
            static_cast<bool>(expected["polarityFlipped"]));
}

TEST(ChainSplitTest, AutoAlignLeavesNoFullRangeReflectionAfterCompletionOrCancel) {
  juce::MemoryBlock wav;
  writeReflection(wav, 28800);  // 600 ms, later than the probe capture
  const auto echo = [&](const char* id, int toneId) {
    auto block = makeIrBlockTree(id, toneId, 100 + toneId, "cab-ir-test.wav", "space");
    block.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(wav), nullptr);
    return block;
  };
  std::vector<float> impulse(kBlock);
  impulse[0] = 0.5f;
  const std::vector<float> silence(96 * kBlock);
  const auto check = [&](const juce::ValueTree& rig, int cancelAfterBlocks, RateConfig cfg = {}) {
    SCOPED_TRACE(cancelAfterBlocks);
    SCOPED_TRACE(rig.getChildWithName("HeadChainBlocks").getNumChildren());
    ChainTestProcessor proc;
    prepare(proc, cfg);
    load(proc, rig);
    setParam(proc, "gateEnabled", 0.0f);
    processStereo(proc, std::vector<float>(12 * kBlock));
    if (cancelAfterBlocks > 0) {
      proc.startAutoOffset();
      processStereo(proc, std::vector<float>(12 * kBlock));
      ASSERT_GT(static_cast<double>(proc.pollAutoOffset()["progress"]), 0.0);
      if (cancelAfterBlocks > 12)
        processStereo(proc, std::vector<float>((cancelAfterBlocks - 12) * kBlock));
      proc.cancelAutoOffset();
    } else {
      ASSERT_EQ(runProbe(proc)["state"].toString(), "done");
    }

    const auto after = processStereo(proc, silence);
    for (const auto* channel : {&after.first, &after.second})
      EXPECT_LT(settledPeak(*channel, 8 * kBlock), 0.001f);
    // The IR still runs and the output has actually unmuted.
    processStereo(proc, impulse);
    EXPECT_GT(settledPeak(processStereo(proc, silence).first, 48 * kBlock), 0.05f);
  };
  const auto parallel = branchedRig({echo("l", 1)}, {echo("r", 2)}, "crossover", true);
  auto head = branchedRig({}, {}, "crossover", true);
  head.getChildWithName("HeadChainBlocks").appendChild(echo("head", 3), nullptr);
  // Complete normally, cancel mid-sweep, or close after capture before polling.
  for (const int cancelAfterBlocks : {0, 12, 40}) {
    check(parallel, cancelAfterBlocks);
    check(head, cancelAfterBlocks);
  }
  check(head, 12, {48000.0, true});
  check(head, 12, {44100.0, false});

  // A reflection already in the shared tail was never exposed to the
  // sweep. It must keep ringing after the probe.
  ChainTestProcessor shared;
  prepare(shared);
  load(shared, branchedRig({}, {}, "crossover", true, {echo("tail", 3)}));
  setParam(shared, "gateEnabled", 0.0f);
  processStereo(shared, std::vector<float>(12 * kBlock));
  processStereo(shared, impulse);
  ASSERT_EQ(runProbe(shared)["state"].toString(), "done");
  EXPECT_GT(settledPeak(processStereo(shared, silence).first, 8 * kBlock), 0.05f);
}

TEST(ChainSplitTest, MultiCoreSchedulingIsBitExact) {
  // The split runs on the audio thread ahead of the fork, so where each
  // chain then runs changes nothing.
  const auto in = makeNoise(240 * kBlock, 2001, 0.1f);
  const auto rig = branchedRig({makeNamBlockTree("blk-l", 1, 100)},
                               {makeNamBlockTree("blk-r", 2, 200, "a2-am-test-2.nam")},
                               "crossover", true, {makeIrBlockTree("blk-cab", 3, 300)});
  StereoOut outs[2];
  for (const bool multiCore : {false, true}) {
    ChainTestProcessor proc;
    proc.setMultiCoreEnabled(multiCore, /*persist=*/false);
    prepare(proc, {48000.0, true});
    load(proc, rig);
    outs[multiCore ? 1 : 0] = processStereo(proc, in);
  }
  ASSERT_GT(settledPeak(outs[0].first), 1e-3f);
  EXPECT_EQ(outs[0].first, outs[1].first);
  EXPECT_EQ(outs[0].second, outs[1].second);
}
