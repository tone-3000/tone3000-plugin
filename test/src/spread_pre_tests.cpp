// Spread Pre tests
//
// Spread placement Pre (Processor.h, setSpreadPre; design notes in
// plugin/docs/stereo-image.md): on a mono chain the Spread runs before the
// chain and each side plays the chain through its own NAM voice. The
// contracts:
//
//   - the output is the chain applied to each side of the doubled input:
//     what Dual Mono makes of the same Spread (without its precedence trim)
//     run ahead of the plugin,
//   - with the Spread off, or at its center detent, Pre is exactly the mono
//     rig: both channels identical, and identical to placement Post,
//   - the NAM engines carry two voices while the placement is Pre on a mono
//     chain; the placement change rebuilds them under the chain-edit mute,
//   - the Spread power switch never mutes or rebuilds: the second voice
//     warms up unheard, then the double fades in; switching off returns to
//     exactly mono,
//   - the placement is inert where the Spread itself is (stereo chains,
//     Dual Mono, a mono rig),
//   - a stereo IR after the amp keeps its stereo image,
//   - the mono-safety meter reads the end of the chain,
//   - the placement is chain routing: the session state, undo/redo and
//     presets carry it, and a snapshot without it restores Post.
//
// Chains are seeded through setStateInformation with model bytes embedded
// (ModelCache), so loads are cache-first and never touch the network.
#include "Processor.h"
#include "Spread.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <cmath>
#include <utility>
#include <vector>

namespace {

constexpr int kBlock = 512;
constexpr int kFrames = 240 * kBlock;
using InputMode = TONE3000Processor::InputMode;

const std::vector<float>& take() {
  static const auto v = makeNoise(kFrames, 4004, 0.1f);
  return v;
}

// Long enough to hear a switch-off out: the downstream filters' tails take
// over a second to ring down to the bit.
const std::vector<float>& longTake() {
  static const auto v = makeNoise(400 * kBlock, 4004, 0.1f);
  return v;
}

juce::ValueTree makeAmpCabState(bool spreadPre, const char* irFile = "cab-ir-test.wav") {
  juce::ValueTree state("ChainSnapshot");
  if (spreadPre)
    state.setProperty("spreadPre", true, nullptr);
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("blk-amp", 1, 100), nullptr);
  lane.appendChild(makeIrBlockTree("blk-cab", 2, 200, irFile), nullptr);
  state.appendChild(lane, nullptr);
  return state;
}

void setParam(TONE3000Processor& proc, const char* id, float value) {
  proc.parameters.getParameter(id)->setValueNotifyingHost(value);
}

// The Spread held still: wobble off, so two runs see the same double.
void setSpread(TONE3000Processor& proc, bool on, float offsetNorm = 1.0f) {
  setParam(proc, "spreadWobbleEnabled", 0.0f);
  setParam(proc, "spreadOffset", offsetNorm);
  setParam(proc, "spreadEnabled", on ? 1.0f : 0.0f);
}

// Loaded, settled and prepared again once the rig is in place (see makeRig
// in dual_mono_tests.cpp for why).
std::unique_ptr<ChainTestProcessor> makeRig(const juce::ValueTree& state,
                                            InputMode mode = InputMode::Stereo,
                                            int outChannels = 2) {
  auto proc = std::make_unique<ChainTestProcessor>();
  proc->setPlayConfigDetails(2, outChannels, kFs, kBlock);
  proc->prepareToPlay(kFs, kBlock);
  proc->restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(*proc)) << "blocks never finished loading from cache";
  proc->setInputMode(mode);
  EXPECT_TRUE(waitForChainLoaded(*proc)) << "engines never settled after the mode change";
  proc->prepareToPlay(kFs, kBlock);
  return proc;
}

float maxDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from,
              size_t to) {
  float diff = 0.0f;
  for (size_t i = from; i < to; ++i)
    diff = std::max(diff, std::abs(a[i] - b[i]));
  return diff;
}

float settledDiff(const std::vector<float>& a, const std::vector<float>& b) {
  return settledMaxChannelDiff(a, b, 48000);
}

float settledPeak(const std::vector<float>& x) {
  float peak = 0.0f;
  for (size_t i = 48000; i < x.size(); ++i)
    peak = std::max(peak, std::abs(x[i]));
  return peak;
}

float correlationOf(TONE3000Processor& proc) {
  return static_cast<float>(proc.getMeterLevels()["correlation"]);
}

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------

// The definition of the placement: the double made first, then each side
// through the chain on its own. Dual Mono fed a Spread run ahead of the
// plugin (same knobs, no precedence trim) is that by construction. The two
// are the same circuit but not the same arithmetic order (the plugin's
// input stage sits on the other side of the Spread), so they agree to
// rounding, not to the bit.
TEST(SpreadPreTest, MatchesDualMonoFedTheSameDouble) {
  auto pre = makeRig(makeAmpCabState(true));
  setSpread(*pre, true);
  const auto [pl, pr] = processStereo(*pre, take());

  Spread spread;
  spread.prepare(kFs, kBlock);
  auto params = SpreadParams::fromNormalized(1.0f, 0.0f, 0.5f, false, true, true);
  params.precedenceTrim = false;
  std::vector<float> sl(take().size()), sr(take().size());
  juce::AudioBuffer<float> buf(2, kBlock);
  for (size_t off = 0; off < take().size(); off += kBlock) {
    buf.copyFrom(0, 0, take().data() + off, kBlock);
    buf.copyFrom(1, 0, take().data() + off, kBlock);
    spread.setTarget(params, true);
    spread.process(buf);
    std::copy(buf.getReadPointer(0), buf.getReadPointer(0) + kBlock, sl.begin() + off);
    std::copy(buf.getReadPointer(1), buf.getReadPointer(1) + kBlock, sr.begin() + off);
  }
  auto dual = makeRig(makeAmpCabState(false), InputMode::DualMono);
  const auto [dl, dr] = processStereoLR(*dual, sl, sr);

  // Past the offset glide (a ~100 ms one-pole, started a warm-up apart in
  // the two runs).
  const size_t from = 2 * 48000;
  const float peak = settledPeak(pl);
  ASSERT_GT(peak, 1e-3f);
  EXPECT_LT(maxDiff(pl, dl, from, pl.size()), 1e-3f * peak);
  EXPECT_LT(maxDiff(pr, dr, from, pr.size()), 1e-3f * peak);
  EXPECT_GT(settledDiff(pl, pr), 1e-2f * peak) << "the two sides should carry different takes";
}

// Spread off: Pre is the mono rig, bit for bit, on both channels.
TEST(SpreadPreTest, SpreadOffIsExactlyTheMonoRig) {
  auto post = makeRig(makeAmpCabState(false));
  const auto [ml, mr] = processStereo(*post, take());
  ASSERT_GT(settledPeak(ml), 1e-3f);

  auto pre = makeRig(makeAmpCabState(true));
  const auto [pl, pr] = processStereo(*pre, take());
  EXPECT_EQ(maxDiff(pl, ml, 0, pl.size()), 0.0f);
  EXPECT_EQ(maxDiff(pr, mr, 0, pr.size()), 0.0f);
  EXPECT_EQ(maxDiff(pl, pr, 0, pl.size()), 0.0f);
}

// The center detent is exactly dual-mono going into the chain, and the two
// voices are the same model on the same signal: the output is mono.
TEST(SpreadPreTest, CenterDetentStaysMono) {
  auto pre = makeRig(makeAmpCabState(true));
  setSpread(*pre, true, 0.5f);
  const auto [pl, pr] = processStereo(*pre, take());
  ASSERT_GT(settledPeak(pl), 1e-3f);
  EXPECT_EQ(settledDiff(pl, pr), 0.0f);
}

// The precedence trim lifts the lagged side for the listener; ahead of an
// amp it would change that side's drive, so Pre leaves it out. With the
// crossover and diffuser off the lagged side is then the dry side delayed:
// the same take through the same amp, at the same level.
TEST(SpreadPreTest, NoPrecedenceTrim) {
  auto pre = makeRig(makeAmpCabState(true));
  setSpread(*pre, true);
  setParam(*pre, "spreadCrossoverEnabled", 0.0f);
  setParam(*pre, "spreadDiffuseEnabled", 0.0f);
  const auto [pl, pr] = processStereo(*pre, take());

  auto rms = [](const std::vector<float>& x) {
    double sum = 0.0;
    for (size_t i = 2 * 48000; i < x.size(); ++i)
      sum += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return std::sqrt(sum / static_cast<double>(x.size() - 2 * 48000));
  };
  ASSERT_GT(rms(pl), 1e-4);
  EXPECT_NEAR(20.0 * std::log10(rms(pr) / rms(pl)), 0.0, 0.1);
  EXPECT_GT(settledDiff(pl, pr), 1e-3f);
}

// ---------------------------------------------------------------------------
// Power switch: warm-up and sleep
// ---------------------------------------------------------------------------

// Switching the Spread on in Pre never mutes or rebuilds. The output stays
// exactly mono while the second voice warms up, then the double fades in;
// switching off fades back to exactly mono.
TEST(SpreadPreTest, PowerSwitchWarmsUpWithoutAMute) {
  auto pre = makeRig(makeAmpCabState(true));
  auto mono = makeRig(makeAmpCabState(false));
  setSpread(*pre, false);
  const auto [ml, mr] = processStereo(*mono, longTake());

  const size_t third = static_cast<size_t>(80 * kBlock);
  std::vector<float> pl(longTake().size()), pr(longTake().size());
  juce::AudioBuffer<float> buffer(2, kBlock);
  juce::MidiBuffer midi;
  for (size_t off = 0; off < longTake().size(); off += kBlock) {
    if (off == third)
      setParam(*pre, "spreadEnabled", 1.0f);
    if (off == 2 * third)
      setParam(*pre, "spreadEnabled", 0.0f);
    buffer.copyFrom(0, 0, longTake().data() + off, kBlock);
    buffer.copyFrom(1, 0, longTake().data() + off, kBlock);
    pre->processBlock(buffer, midi);
    EXPECT_FALSE(pre->isChainEditFadeHeld()) << "the power switch must not mute, at " << off;
    std::copy(buffer.getReadPointer(0), buffer.getReadPointer(0) + kBlock, pl.begin() + off);
    std::copy(buffer.getReadPointer(1), buffer.getReadPointer(1) + kBlock, pr.begin() + off);
  }
  EXPECT_EQ(pre->namEngineVoiceCount("blk-amp"), 2);

  // Off: the mono rig, exactly.
  EXPECT_EQ(maxDiff(pl, ml, 0, third), 0.0f);
  EXPECT_EQ(maxDiff(pr, mr, 0, third), 0.0f);

  // On: still exactly the mono rig through the first callback (the voice is
  // warming, unheard), and a real double by the end of the stretch.
  EXPECT_EQ(maxDiff(pl, ml, third, third + kBlock), 0.0f);
  EXPECT_EQ(maxDiff(pr, mr, third, third + kBlock), 0.0f);
  EXPECT_GT(maxDiff(pl, pr, 2 * third - 20 * kBlock, 2 * third), 1e-3f);

  // The engage is a fade, not a step: no sample-to-sample jump on either
  // side beyond what the mono rig itself makes on this take.
  auto maxStep = [](const std::vector<float>& x, size_t from, size_t to) {
    float step = 0.0f;
    for (size_t i = from + 1; i < to; ++i)
      step = std::max(step, std::abs(x[i] - x[i - 1]));
    return step;
  };
  const float monoStep = maxStep(ml, 0, ml.size());
  EXPECT_LT(maxStep(pl, third, pl.size()), 1.5f * monoStep);
  EXPECT_LT(maxStep(pr, third, pr.size()), 1.5f * monoStep);

  // Off again: back to exactly mono once the fade has landed and the
  // filter tails have rung out.
  EXPECT_EQ(maxDiff(pl, pr, pl.size() - 20 * kBlock, pl.size()), 0.0f);
  EXPECT_EQ(maxDiff(pl, ml, pl.size() - 20 * kBlock, pl.size()), 0.0f);
}

// ---------------------------------------------------------------------------
// Engine voices
// ---------------------------------------------------------------------------

// Two voices while the placement is Pre on a mono chain, one otherwise. The
// placement change rebuilds the engines under the chain-edit mute; stereo
// chains and Dual Mono keep their own requirement.
TEST(SpreadPreTest, EngineVoicesFollowThePlacement) {
  auto proc = makeRig(makeAmpCabState(false));
  EXPECT_FALSE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 1);

  proc->setSpreadPre(true);
  EXPECT_TRUE(proc->isChainEditFadeHeld()) << "the rebuild should ride a held mute";
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_TRUE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);
  EXPECT_TRUE(static_cast<bool>(proc->getChainState(-1)["spreadPre"]));

  // The power switch does not move the requirement.
  setParam(*proc, "spreadEnabled", 1.0f);
  EXPECT_FALSE(proc->isChainEditFadeHeld());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);

  // Stereo chains don't use the second voice; the placement stays put.
  proc->setStereoMode(true);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_TRUE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 1);
  proc->setStereoMode(false);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);

  // Dual Mono already wants two: leaving Pre under it changes nothing.
  proc->setInputMode(InputMode::DualMono);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);
  proc->setSpreadPre(false);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);

  proc->setInputMode(InputMode::Stereo);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_FALSE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 1);
  EXPECT_FALSE(static_cast<bool>(proc->getChainState(-1)["spreadPre"]));
}

// ---------------------------------------------------------------------------
// Where the placement is inert
// ---------------------------------------------------------------------------

// Dual Mono outputs two real takes; the Spread is idle there in either
// placement.
TEST(SpreadPreTest, InertInDualMono) {
  const auto inR = makeNoise(kFrames, 5005, 0.1f);
  auto plain = makeRig(makeAmpCabState(false), InputMode::DualMono);
  const auto [dl, dr] = processStereoLR(*plain, take(), inR);

  auto pre = makeRig(makeAmpCabState(true), InputMode::DualMono);
  setSpread(*pre, true);
  const auto [pl, pr] = processStereoLR(*pre, take(), inR);
  EXPECT_EQ(settledDiff(dl, pl), 0.0f);
  EXPECT_EQ(settledDiff(dr, pr), 0.0f);
}

// Stereo chains: the Spread parameter and its placement change nothing.
TEST(SpreadPreTest, InertWithStereoChains) {
  auto stereoState = [](bool spreadPre) {
    juce::ValueTree state("ChainSnapshot");
    state.setProperty("stereoEnabled", true, nullptr);
    if (spreadPre)
      state.setProperty("spreadPre", true, nullptr);
    juce::ValueTree left("ChainBlocks"), right("RightChainBlocks");
    left.appendChild(makeNamBlockTree("blk-amp-l", 1, 100), nullptr);
    right.appendChild(makeNamBlockTree("blk-amp-r", 2, 200, "a2-am-test-2.nam"), nullptr);
    state.appendChild(left, nullptr);
    state.appendChild(right, nullptr);
    return state;
  };
  auto plain = makeRig(stereoState(false));
  const auto [sl, sr] = processStereo(*plain, take());

  for (const bool on : {false, true}) {
    SCOPED_TRACE(on ? "spread on" : "spread off");
    auto pre = makeRig(stereoState(true));
    setSpread(*pre, on);
    EXPECT_EQ(pre->namEngineVoiceCount("blk-amp-l"), 1);
    const auto [pl, pr] = processStereo(*pre, take());
    EXPECT_EQ(maxDiff(pl, sl, 0, pl.size()), 0.0f);
    EXPECT_EQ(maxDiff(pr, sr, 0, pr.size()), 0.0f);
  }
}

// A mono rig can't reproduce the double: Pre with the Spread on is the
// plain mono output.
TEST(SpreadPreTest, InertOnMonoRig) {
  auto run = [](bool spreadPre) {
    auto proc = makeRig(makeAmpCabState(spreadPre), InputMode::Stereo, 1);
    setSpread(*proc, true);
    return processStereo(*proc, take()).first;
  };
  const auto post = run(false);
  const auto pre = run(true);
  ASSERT_GT(settledPeak(post), 1e-3f);
  EXPECT_EQ(maxDiff(pre, post, 0, pre.size()), 0.0f);
}

// ---------------------------------------------------------------------------
// Stereo IR and the meter
// ---------------------------------------------------------------------------

// The second voice is the Spread's, not an input mode: a stereo IR after
// the amp still runs both kernels.
TEST(SpreadPreTest, StereoIrKeepsItsImage) {
  auto pre = makeRig(makeAmpCabState(true, "reverb-ir-stereo-test.wav"));
  const juce::var state = pre->getChainState(-1);
  juce::String image;
  if (const auto* lane = state["chain"].getArray())
    for (const auto& item : *lane)
      if (item["blockId"].toString() == "blk-cab")
        image = item["irImage"].toString();
  EXPECT_EQ(image, "stereo");
  const auto [l, r] = processStereo(*pre, take());
  EXPECT_GT(settledDiff(l, r), 1e-3f) << "a stereo IR should decorrelate the channels";
}

TEST(SpreadPreTest, PostSourceIsUnchangedWithADryEffectAfterAStereoIr) {
  const auto state = makeAmpCabState(false, "reverb-ir-stereo-test.wav");
  auto reference = makeRig(state);
  auto dry = makeRig(state);
  const auto id = dry->addEffect(ChainEffect::delay);
  ASSERT_TRUE(dry->setBlockParam(id, "mix", 0.0));
  for (auto* proc : {reference.get(), dry.get()}) {
    proc->setNonRealtime(true);
    setSpread(*proc, true, 0.5f);
    processStereo(*proc, std::vector<float>(96 * kBlock), kBlock);
  }
  const auto plain = processStereo(*reference, take());
  const auto withFx = processStereo(*dry, take());
  EXPECT_GT(settledPeak(plain.first), 0.001f);
  EXPECT_LT(settledDiff(plain.first, withFx.first), 1.0e-5f);
  EXPECT_LT(settledDiff(plain.second, withFx.second), 1.0e-5f);
}

TEST(SpreadPreTest, PitchPedalBetweenAmpAndStereoCabKeepsThePostSource) {
  const auto render = [](const juce::ValueTree& state, bool spread = true) {
    auto proc = makeRig(state);
    if (state.getChildWithName("ChainBlocks").getNumChildren() == 3)
      EXPECT_EQ(proc->getChainState(-1)["chain"][1]["effect"].toString(), "whammy");
    proc->setNonRealtime(true);
    setParam(*proc, "spreadCrossoverEnabled", 0);
    setSpread(*proc, spread, 0.5f);
    processStereo(*proc, std::vector<float>(96 * kBlock), kBlock);
    return processStereo(*proc, take());
  };
  const auto state = makeAmpCabState(false, "reverb-ir-stereo-test.wav");
  const auto plain = render(state);
  ASSERT_GT(settledPeak(plain.first), 0.001f);
  auto rig = state.createCopy();
  juce::ValueTree pedal("ChainBlock");
  pedal.setProperty("id", "pedal", nullptr);
  pedal.setProperty("type", "insert", nullptr);
  pedal.setProperty("effectType", "whammy", nullptr);
  rig.getChildWithName("ChainBlocks").addChild(pedal, 1, nullptr);
  for (const auto& [enabled, mix] : {std::pair{false, 1.0}, std::pair{true, 0.0}, std::pair{true, 1.0}}) {
    SCOPED_TRACE(enabled ? (mix == 0 ? "dry" : "wet") : "bypassed");
    pedal.setProperty("enabled", enabled, nullptr);
    pedal.setProperty("mix", mix, nullptr);
    const auto withFx = render(rig);
    EXPECT_LT(settledDiff(plain.first, withFx.first), 1.0e-5f);
    EXPECT_LT(settledDiff(plain.second, withFx.second), 1.0e-5f);
  }

  // With the crossover off and offset centred, both sides must be the
  // shifted cab's left channel. Averaging the two would change its tone.
  pedal.setProperty("enabled", true, nullptr);
  pedal.setProperty("mix", 1.0, nullptr);
  pedal.setProperty("fxPedal", 1.0, nullptr);
  const auto shifted = render(rig, false);
  ASSERT_GT(settledDiff(shifted.first, shifted.second), 1.0e-3f);
  ASSERT_GT(settledDiff(plain.first, shifted.first), 1.0e-3f);
  const auto doubled = render(rig);
  EXPECT_LT(settledDiff(shifted.first, doubled.first), 1.0e-5f);
  EXPECT_LT(settledDiff(shifted.first, doubled.second), 1.0e-5f);
}

TEST(SpreadPreTest, MonoAmpEndsTheStereoReturnBeforeAStereoCab) {
  const auto state = makeAmpCabState(false, "reverb-ir-stereo-test.wav");
  auto reference = makeRig(state);
  auto pre = makeRig(state);
  // A real stereo return: Bounce sends twice the mono signal to the
  // left only. Its mid is exactly the input delayed by 32 ms.
  const auto id = pre->addEffect(ChainEffect::delay);
  ASSERT_FALSE(id.empty());
  ASSERT_TRUE(pre->setBlockParam(id, "mix", 1));
  ASSERT_TRUE(pre->setBlockParam(id, "fxTime", 32));
  ASSERT_TRUE(pre->setBlockParam(id, "fxFeedback", 0));
  ASSERT_TRUE(pre->setBlockParam(id, "fxPingPong", 1));
  const auto rig = pre->getChainState(-1);
  std::vector<std::string> order{id};
  for (const auto& item : *rig["chain"].getArray()) {
    const auto slot = item["blockId"].toString().toStdString();
    if (slot != id)
      order.push_back(slot);
  }
  ASSERT_TRUE(pre->reorderChainBlocks(order));
  for (auto* proc : {reference.get(), pre.get()}) {
    proc->setNonRealtime(true);
    setParam(*proc, "gateEnabled", 0);
    setSpread(*proc, true, 0.5f);
    processStereo(*proc, std::vector<float>(96 * kBlock), kBlock);
  }
  auto delayed = take();
  delayed.insert(delayed.begin(), 32 * 48, 0.0f);
  delayed.resize(take().size());
  const auto plain = processStereo(*reference, delayed);
  const auto withFx = processStereo(*pre, take());
  EXPECT_GT(settledPeak(plain.first), 0.001f);
  EXPECT_LT(settledDiff(plain.first, withFx.first), 1.0e-5f);
  EXPECT_LT(settledDiff(plain.second, withFx.second), 1.0e-5f);
}

TEST(SpreadPreTest, ChangingPostSourceDoesNotStepAtTheBufferBoundary) {
  Spread deck;
  deck.prepare(kFs, kBlock);
  SpreadParams params;
  params.offsetMs = 0;
  params.crossoverOn = false;
  params.wobbleDepth = 0;
  deck.setTarget(params, true);
  juce::AudioBuffer<float> buffer(2, kBlock);
  auto last = 0.0f;
  for (int block = 0; block < 24; ++block) {
    std::fill_n(buffer.getWritePointer(0), kBlock, 0.5f);
    std::fill_n(buffer.getWritePointer(1), kBlock, -0.5f);
    deck.process(buffer, block >= 8 && block < 16);
    for (int i = 0; i < kBlock; ++i) {
      const auto sample = buffer.getSample(0, i);
      if (block >= 8)
        ASSERT_LT(std::abs(sample - last), 0.001f);
      last = sample;
    }
    if (block == 7 || block == 23)
      EXPECT_NEAR(last, 0.5f, 1.0e-6f);
    if (block == 15)
      EXPECT_NEAR(last, 0.0f, 1.0e-6f);
  }
}

// The meter reads the chain output: 1 while the Spread is idle, below it
// once the double is heard, and 1 again after switching off.
TEST(SpreadPreTest, MeterReadsTheChainOutput) {
  auto pre = makeRig(makeAmpCabState(true));
  setSpread(*pre, false);
  processStereo(*pre, take());
  EXPECT_EQ(correlationOf(*pre), 1.0f);

  setParam(*pre, "spreadEnabled", 1.0f);
  processStereo(*pre, take());
  EXPECT_LT(correlationOf(*pre), 0.95f);

  setParam(*pre, "spreadEnabled", 0.0f);
  processStereo(*pre, take());
  EXPECT_EQ(correlationOf(*pre), 1.0f);
}

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

TEST(SpreadPreTest, SnapshotWithoutThePropertyRestoresPost) {
  auto proc = makeRig(makeAmpCabState(false));
  EXPECT_FALSE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 1);
}

// A session saved in Pre restores in Pre with two-voice engines built
// straight away.
TEST(SpreadPreTest, SurvivesStateSaveRestore) {
  auto proc = makeRig(makeAmpCabState(false));
  proc->setSpreadPre(true);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  juce::MemoryBlock saved;
  proc->getStateInformation(saved);

  ChainTestProcessor restored;
  restored.setPlayConfigDetails(2, 2, kFs, kBlock);
  restored.prepareToPlay(kFs, kBlock);
  restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  ASSERT_TRUE(waitForChainLoaded(restored));
  EXPECT_TRUE(restored.isSpreadPre());
  EXPECT_EQ(restored.namEngineVoiceCount("blk-amp"), 2);
}

TEST(SpreadPreTest, UndoAndRedoCarryThePlacement) {
  auto proc = makeRig(makeAmpCabState(false));
  proc->setSpreadPre(true);
  ASSERT_TRUE(waitForChainLoaded(*proc));

  ASSERT_TRUE(proc->undoChain());
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_FALSE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 1);

  ASSERT_TRUE(proc->redoChain());
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_TRUE(proc->isSpreadPre());
  EXPECT_EQ(proc->namEngineVoiceCount("blk-amp"), 2);
}

// A preset saved in Pre brings the placement back into a Post session.
TEST(SpreadPreTest, PresetsCarryThePlacement) {
  auto proc = makeRig(makeAmpCabState(true));
  const juce::File tmp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("t3k-spread-pre-tests-" + juce::Uuid().toString());
  tmp.createDirectory();
  proc->setPresetStoreForTesting(tmp);
  const juce::var preset = proc->savePreset("Doubled");
  ASSERT_TRUE(preset.isObject());

  proc->setSpreadPre(false);
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_FALSE(proc->isSpreadPre());

  ASSERT_TRUE(proc->loadPreset(preset["id"].toString()));
  ASSERT_TRUE(waitForChainLoaded(*proc));
  EXPECT_TRUE(proc->isSpreadPre());
  const juce::var chain = proc->getChainState(-1);
  std::string ampId;
  if (const auto* lane = chain["chain"].getArray())
    for (const auto& item : *lane)
      if (item["kind"].toString() == "tone" && item["tone"]["format"].toString() == "nam")
        ampId = item["blockId"].toString().toStdString();
  ASSERT_FALSE(ampId.empty());
  EXPECT_EQ(proc->namEngineVoiceCount(ampId), 2);
  tmp.deleteRecursively();
}

}  // namespace
