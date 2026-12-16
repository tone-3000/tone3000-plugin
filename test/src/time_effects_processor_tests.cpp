// Exercise the real chain, including the host-rate boundary, rather than a
// second copy of the effects' DSP. All model bytes come from the test assets.
#include "chain_test_helpers.h"

#include <cmath>
#include <limits>

namespace {

void prepare(ChainTestProcessor& proc, int block = 512, int channels = 2, int rate = 48000) {
  proc.setPlayConfigDetails(channels, channels, rate, block);
  proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  proc.prepareToPlay(rate, block);
}

std::string delay(ChainTestProcessor& proc, int ms, const std::string& slot = {}) {
  const auto id = proc.addEffect(ChainEffect::delay, slot);
  EXPECT_FALSE(id.empty());
  EXPECT_TRUE(proc.setBlockParam(id, "fxTime", ms));
  EXPECT_TRUE(proc.setBlockParam(id, "fxFeedback", 0));
  EXPECT_TRUE(proc.setBlockParam(id, "mix", 1));
  return id;
}

// Include real empty-slot ids: reorderChainBlocks takes a whole lane.
LaneIds slots(const ChainTestProcessor& proc, const char* lane = "chain") {
  LaneIds result;
  const auto state = proc.getChainState(-1);
  if (const auto* items = state[lane].getArray())
    for (const auto& item : *items)
      result.push_back(item["blockId"].toString().toStdString());
  return result;
}

TEST(TimeEffectsProcessorTest, MovingDelayAcrossAnAmpChangesWhatDrivesTheModel) {
  constexpr int lag = 2400;  // 50 ms
  const auto mixEcho = [](const std::vector<float>& audio) {
    std::vector<float> out(audio.size());
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = 0.5f * (audio[i] + (i < lag ? 0.0f : audio[i - lag]));
    return out;
  };
  // Half-wet is deliberate: a pure time shift would commute with an amp.
  // Predict each order using a bare amp and an offline two-tap mix.
  auto input = makeNoise(16384, 73, 0.15f);
  input.insert(input.begin(), 12288, 0.0f);  // settle the edit and power fades
  const auto loadAmp = [](ChainTestProcessor& proc) {
    prepare(proc);
    juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks");
    left.appendChild(makeNamBlockTree("amp", 1, 101), nullptr);
    rig.appendChild(left, nullptr);
    proc.restoreFromTree(rig);
    ASSERT_TRUE(waitForChainLoaded(proc));
  };
  const auto ampOnly = [&](const std::vector<float>& in) {
    ChainTestProcessor proc;
    loadAmp(proc);
    return processStereo(proc, in).first;
  };
  const auto before = ampOnly(mixEcho(input));
  const auto after = mixEcho(ampOnly(input));
  constexpr size_t settled = 16384;
  ASSERT_GT(settledMaxChannelDiff(before, after, settled), 0.005f);

  ChainTestProcessor proc;
  loadAmp(proc);
  const auto id = delay(proc, 50);
  ASSERT_TRUE(proc.setBlockParam(id, "mix", 0.5));
  auto order = slots(proc);
  ASSERT_GE(order.size(), 2u);
  ASSERT_EQ(order[0], "amp");
  ASSERT_EQ(order[1], id);
  const auto post = processStereo(proc, input).first;
  EXPECT_LT(settledMaxChannelDiff(post, after, settled), 0.0005f);

  letAudioGoIdle();
  std::swap(order[0], order[1]);
  ASSERT_TRUE(proc.reorderChainBlocks(order));
  const auto pre = processStereo(proc, input).first;
  EXPECT_LT(settledMaxChannelDiff(pre, before, settled), 0.0005f);
}

TEST(TimeEffectsProcessorTest, DelayTimeTracksTheHostClockWithoutAddingPluginLatency) {
  constexpr int block = 127;
  for (const int rate : {44100, 48000, 96000}) {
    for (const int channels : {1, 2}) {
      for (const bool oversample : {false, true}) {
        SCOPED_TRACE(rate);
        SCOPED_TRACE(channels);
        SCOPED_TRACE(oversample);
        const auto render = [&](bool wet) {
          ChainTestProcessor proc;
          if (oversample) {
            proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1);
            proc.parameters.getParameter("osFactor")->setValueNotifyingHost(1);  // 8x
          }
          prepare(proc, block, channels, rate);
          const auto latency = proc.getLatencySamples();
          if (wet)
            delay(proc, 100);
          juce::AudioBuffer<float> audio(channels, block);
          juce::MidiBuffer midi;
          std::vector<float> out;
          for (int i = -64; i * block < rate / 5; ++i) {
            audio.clear();
            // A single host sample can fall between decimation phases.
            if (i == 0)
              for (int ch = 0; ch < channels; ++ch)
                for (int j = 0; j <= 32; ++j)
                  audio.setSample(ch, j, 0.25f * (1 - std::cos(j * kPi / 16)));
            proc.processBlock(audio, midi);
            if (i >= 0)
              out.insert(out.end(), audio.getReadPointer(0), audio.getReadPointer(0) + block);
          }
          EXPECT_EQ(proc.getLatencySamples(), latency);
          return out;
        };
        auto expected = render(false);
        const auto wet = render(true);
        ASSERT_GT(*std::max_element(expected.begin(), expected.end()), 0.1f);
        expected.insert(expected.begin(), rate / 10, 0.0f);
        expected.resize(wet.size());
        EXPECT_LT(settledMaxChannelDiff(wet, expected, 0), 0.001f);
      }
    }
  }
}

// At 48 kHz a wet-only integral delay must have no dry leak or other hits.
// The output DC blocker contributes a small decaying tail after the impulse.
void expectHit(const std::vector<float>& out, int sample) {
  ASSERT_LT(static_cast<size_t>(sample), out.size());
  EXPECT_NEAR(out[sample], 0.5f, 0.001f);
  float leak = 0;
  for (int i = 0; i < static_cast<int>(out.size()); ++i)
    if (i != sample)
      leak = std::max(leak, std::abs(out[i]));
  EXPECT_LT(leak, 0.001f);
}

TEST(TimeEffectsProcessorTest, SharedHeadAndTailSurroundIndependentLanes) {
  ChainTestProcessor proc;
  prepare(proc);
  proc.setStereoMode(true);
  const auto head = delay(proc, 20);
  const auto left = delay(proc, 30);
  ASSERT_TRUE(proc.setChainBranch("left", head));
  ASSERT_TRUE(proc.setChainMerge("left", left));
  const auto rightSlots = slots(proc, "chainRight");
  const auto tailSlots = slots(proc, "chainTail");
  ASSERT_FALSE(rightSlots.empty());
  ASSERT_FALSE(tailSlots.empty());
  const auto right = proc.addEffect(ChainEffect::flanger, rightSlots.front());
  ASSERT_FALSE(right.empty());
  ASSERT_TRUE(proc.setBlockParam(right, "fxDepth", 0));  // park the tap at 3 ms
  ASSERT_TRUE(proc.setBlockParam(right, "fxFeedback", 0));
  ASSERT_TRUE(proc.setBlockParam(right, "mix", 1));
  const auto tail = delay(proc, 40, tailSlots.front());
  EXPECT_EQ(slots(proc, "chainHead"), LaneIds{head});
  EXPECT_EQ(slots(proc), LaneIds{left});
  EXPECT_EQ(slots(proc, "chainRight"), LaneIds{right});
  EXPECT_EQ(slots(proc, "chainTail").at(0), tail);

  constexpr int onset = 4096;
  std::vector<float> in(12288);
  in[onset] = 0.5f;
  const auto [l, r] = processStereo(proc, in);
  expectHit(l, onset + (20 + 30 + 40) * 48);
  expectHit(r, onset + (20 + 3 + 40) * 48);

  letAudioGoIdle();
  ASSERT_TRUE(proc.moveBlockToChain(right, "left", 0));
  const auto [movedL, movedR] = processStereo(proc, in);
  expectHit(movedL, onset + (20 + 3 + 30 + 40) * 48);
  expectHit(movedR, onset + (20 + 40) * 48);
}

TEST(TimeEffectsProcessorTest, DuplicatesAndClipboardHaveIndependentTimeAndHistory) {
  ChainTestProcessor proc;
  prepare(proc);
  const auto first = delay(proc, 20);
  const auto second = proc.duplicateChainBlock(first, "left", 1);
  ASSERT_FALSE(second.empty());
  ASSERT_NE(first, second);
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.04, 0.0001);
  ASSERT_TRUE(proc.setBlockParam(second, "fxTime", 30));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.05, 0.0001);
  ASSERT_TRUE(proc.copyChainBlock(second));
  ASSERT_TRUE(proc.removeChainBlock(second));
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.02, 0.0001);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.05, 0.0001);
  ASSERT_TRUE(proc.redoChain());
  EXPECT_NEAR(proc.getTailLengthSeconds(), 2.02, 0.0001);
  const auto pasted = proc.pasteChainBlock("left", 1);
  ASSERT_FALSE(pasted.empty());
  EXPECT_NE(pasted, second);
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto state = proc.getChainState(-1);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][0]["params"]["fxTime"]), 20);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][1]["params"]["fxTime"]), 30);
  std::vector<float> in(8192);
  in[4096] = 0.5f;
  expectHit(processStereo(proc, in).first, 4096 + 50 * 48);
}

}  // namespace
