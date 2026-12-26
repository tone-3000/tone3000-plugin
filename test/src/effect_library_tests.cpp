#include "chain_test_helpers.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace {

void startRig(ChainTestProcessor& p) {
  p.setPlayConfigDetails(2, 2, 48000, 128);
  p.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0);
  p.prepareToPlay(48000, 128);
}

TEST(EffectLibraryTest, EveryMenuEntryHasAUniqueKeyAndBoundedControls) {
  std::set<std::string> ids;
  for (auto kind : allEffects) {
    SCOPED_TRACE(effectTitle(kind));
    EXPECT_TRUE(ids.insert(effectToString(kind).toStdString()).second);
    EXPECT_EQ(effectFromString(effectToString(kind)), kind);
    EXPECT_EQ(chainEffect(effectBlockType(kind)), kind);
    std::set<std::string> keys;
    auto values = defaultEffectParams(kind);
    int basic = 0, advanced = 0;
    for (const auto& c : effectControls(kind)) {
      SCOPED_TRACE(c.key);
      EXPECT_TRUE(keys.insert(c.key).second);
      EXPECT_EQ(values.*c.member, c.initial);
      EXPECT_LT(c.min, c.max);
      EXPECT_GE(c.initial, c.min);
      EXPECT_LE(c.initial, c.max);
      EXPECT_TRUE(!c.log || c.min > 0);
      if (c.advanced) ++advanced;
      else ++basic;
      EXPECT_FALSE(setEffectParam(values, kind, c.key, std::numeric_limits<double>::quiet_NaN()));
      EXPECT_EQ(values.*c.member, c.initial);
      EXPECT_TRUE(setEffectParam(values, kind, c.key, -1.0e90));
      EXPECT_EQ(values.*c.member, c.min);
      EXPECT_TRUE(setEffectParam(values, kind, c.key, 1.0e90));
      EXPECT_EQ(values.*c.member, c.max);
    }
    EXPECT_GE(basic, 1);
    EXPECT_LE(basic, 3);
    EXPECT_GE(advanced, 1);
    EXPECT_LE(advanced, 6);
  }
  EXPECT_EQ(ids.size(), 12u);
}

TEST(EffectLibraryTest, WholeLibrarySurvivesAProjectRoundTripAndPlaysAtTheConfiguredRate) {
  ChainTestProcessor source;
  startRig(source);
  const int initialLatency = source.getLatencySamples();
  for (auto kind : allEffects) {
    const auto id = source.addEffect(kind);
    ASSERT_FALSE(id.empty()) << effectTitle(kind);
    for (const auto& c : effectControls(kind))
      ASSERT_TRUE(source.setBlockParam(id, c.key, c.initial == c.min ? c.max : c.min));
  }
  juce::MemoryBlock data;
  source.getStateInformation(data);
  ChainTestProcessor destination;
  destination.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
  startRig(destination);
  ASSERT_TRUE(waitForChainLoaded(destination));
  EXPECT_EQ(destination.getLatencySamples(), initialLatency);

  const auto chain = destination.getChainState(-1)["chain"];
  ASSERT_TRUE(chain.isArray());
  for (int i = 0; i < static_cast<int>(allEffects.size()); ++i) {
    const auto kind = allEffects[static_cast<size_t>(i)];
    SCOPED_TRACE(effectTitle(kind));
    ASSERT_EQ(chain[i]["effect"].toString(), effectToString(kind));
    const auto& params = chain[i]["params"];
    for (const auto& c : effectControls(kind)) {
      ASSERT_TRUE(params.hasProperty(c.key)) << c.key;
      EXPECT_FLOAT_EQ(static_cast<float>(params[c.key]), c.initial == c.min ? c.max : c.min) << c.key;
    }
  }
  const auto [left, right] = processStereo(destination, makeNoise(96000, 53, 0.1f), 128);
  for (const auto* output : {&left, &right})
    EXPECT_TRUE(std::all_of(output->begin(), output->end(), [](float v) { return std::isfinite(v); }));
}

struct Tempo : juce::AudioPlayHead {
  juce::Optional<PositionInfo> getPosition() const override {
    PositionInfo info;
    info.setBpm(150.0);
    return info;
  }
};

TEST(EffectLibraryTest, SyncFollowsTheHostOrUsesTheSavedTempo) {
  auto p = defaultEffectParams(ChainEffect::delay);
  p.fxSync = 4;
  EXPECT_FLOAT_EQ(delayTimeMs(p, 0), 375);
  EXPECT_FLOAT_EQ(delayTimeMs(p, std::numeric_limits<double>::quiet_NaN()), 375);
  EXPECT_FLOAT_EQ(delayTimeMs(p, 150), 300);
  p.fxSync = 7;
  EXPECT_FLOAT_EQ(delayTimeMs(p, 30), 2000);
  p.fxSync = 2;
  EXPECT_NEAR(delayTimeMs(p, 100), 200, 1.0e-5);

  for (bool followHost : {false, true}) {
    Tempo tempo;
    ChainTestProcessor proc;
    proc.setPlayHead(&tempo);
    startRig(proc);
    const auto id = proc.addEffect(ChainEffect::delay);
    ASSERT_TRUE(proc.setBlockParam(id, "fxSync", 4));
    ASSERT_TRUE(proc.setBlockParam(id, "fxHost", followHost ? 1 : 0));
    ASSERT_TRUE(proc.setBlockParam(id, "fxFeedback", 0));
    ASSERT_TRUE(proc.setBlockParam(id, "mix", 1));
    std::vector<float> hit(24576);
    hit[4096] = 0.5f;
    const auto out = processStereo(proc, hit, 128).first;
    const auto peak = std::max_element(out.begin(), out.end());
    EXPECT_EQ(peak - out.begin(), 4096 + (followHost ? 14400 : 18000));
    EXPECT_NEAR(*peak, 0.5f, 0.001f);
    proc.setPlayHead(nullptr);
  }
}

TEST(EffectLibraryTest, PowerOffKeepsTheLastSyncedDelayOnHostTempoDuringTheFade) {
  Tempo tempo;
  ChainTestProcessor proc;
  proc.setPlayHead(&tempo);
  startRig(proc);
  const auto id = proc.addEffect(ChainEffect::delay);
  ASSERT_TRUE(proc.setBlockParam(id, "fxSync", 4));
  ASSERT_TRUE(proc.setBlockParam(id, "fxFeedback", 0));
  ASSERT_TRUE(proc.setBlockParam(id, "mix", 1));
  // At 150 BPM the only repeat has already passed. Switching to the saved
  // 120 BPM on bypass would play it again 512 samples into the fade.
  constexpr int hostDelay = 14400, savedDelay = 18000, intoFade = 512;
  std::vector<float> hit(176 * 128);
  const auto onset = hit.size() + intoFade - savedDelay;
  hit[onset] = 0.5f;
  const auto out = processStereo(proc, hit, 128).first;
  EXPECT_NEAR(out[onset + hostDelay], 0.5f, 0.001f);
  ASSERT_TRUE(proc.setBlockParam(id, "enabled", 0));
  EXPECT_DOUBLE_EQ(proc.getTailLengthSeconds(), 2.0);
  const auto fade = processStereo(proc, std::vector<float>(1024), 128).first;
  EXPECT_NEAR(fade[intoFade], 0.0f, 0.001f);
  proc.setPlayHead(nullptr);
}

TEST(EffectLibraryTest, ManualMoveAfterAMidiOnlyCallbackWinsOnResume) {
  ChainTestProcessor proc;
  startRig(proc);
  const auto id = proc.addEffect(ChainEffect::whammy);
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block1Pedal", 11));
  juce::AudioBuffer<float> empty(2, 0), audio(2, 128);
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 127), 0);
  proc.processBlock(empty, midi);
  EXPECT_FLOAT_EQ(static_cast<float>(proc.getChainState(-1)["chain"][0]["params"]["fxPedal"]), 1);
  ASSERT_TRUE(proc.setBlockParam(id, "fxPedal", 0.25));
  midi.clear();
  audio.clear();
  proc.processBlock(audio, midi);
  EXPECT_FLOAT_EQ(static_cast<float>(proc.getChainState(-1)["chain"][0]["params"]["fxPedal"]), 0.25f);
}

TEST(EffectLibraryTest, EditingOnePedalPreservesOtherPendingControllerMoves) {
  ChainTestProcessor proc;
  startRig(proc);
  const auto id = proc.addEffect(ChainEffect::whammy);
  ASSERT_FALSE(proc.addEffect(ChainEffect::whammy).empty());
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block1Pedal", 11));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block2Pedal", 11));
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 127), 0);
  // A splice held the chain. MIDI arrived but no render could consume it.
  proc.midiMapper.processMidi(midi);
  ASSERT_TRUE(proc.setBlockParam(id, "fxPedal", 0.25));
  midi.clear();
  juce::AudioBuffer<float> audio(2, 128);
  audio.clear();
  proc.processBlock(audio, midi);
  const auto state = proc.getChainState(-1);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][0]["params"]["fxPedal"]), 0.25f);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][1]["params"]["fxPedal"]), 1.0f);
}

TEST(EffectLibraryTest, UndoDoesNotInheritAnUnrenderedPedalMove) {
  ChainTestProcessor proc;
  startRig(proc);
  const auto id = proc.addEffect(ChainEffect::whammy);
  ASSERT_TRUE(proc.setBlockParam(id, "fxPedal", 0.25));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block1Pedal", 11));
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 127), 0);
  proc.midiMapper.processMidi(midi);
  ASSERT_TRUE(proc.undoChain());
  processStereo(proc, std::vector<float>(1024), 128);
  const auto state = proc.getChainState(-1);
  ASSERT_EQ(state["chain"][0]["blockId"].toString().toStdString(), id);
  EXPECT_FLOAT_EQ(static_cast<float>(state["chain"][0]["params"]["fxPedal"]), 0.0f);
}

TEST(EffectLibraryTest, ExpressionFollowsAHeadPositionAndDoesNotCreateUndoSteps) {
  ChainTestProcessor proc;
  startRig(proc);
  proc.setStereoMode(true);
  const auto id = proc.addEffect(ChainEffect::whammy);
  ASSERT_FALSE(id.empty());
  ASSERT_FALSE(proc.addEffect(ChainEffect::flanger).empty());
  ASSERT_TRUE(proc.setChainBranch("left", id));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("rightBlock1Pedal", 11));
  ASSERT_TRUE(proc.midiMapper.setCcMapping("block1Pedal", 12));
  auto pedal = [&](int cc, int value) {
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::controllerEvent(1, cc, value), 0);
    juce::AudioBuffer<float> buffer(2, 128);
    buffer.clear();
    proc.processBlock(buffer, midi);
    const auto state = proc.getChainState(-1);
    return static_cast<float>(state["chainHead"][0]["params"]["fxPedal"]);
  };
  EXPECT_FLOAT_EQ(pedal(11, 127), 1.0f);
  EXPECT_NEAR(pedal(12, 64), 64.0f / 127, 1.0e-6f);
  letAudioGoIdle();
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(proc.getChainState(-1)["chain"][0]["blockId"].toString().toStdString(), id);
  proc.setStereoMode(false);
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::controllerEvent(1, 11, 127), 0);
  juce::AudioBuffer<float> buffer(2, 128);
  buffer.clear();
  proc.processBlock(buffer, midi);
  EXPECT_FLOAT_EQ(static_cast<float>(proc.getChainState(-1)["chain"][0]["params"]["fxPedal"]), 0);
}
}  // namespace
