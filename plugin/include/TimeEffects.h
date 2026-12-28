#pragma once
#include "ChainEffect.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <memory>

// One prepared processor per effect block. The chain owns EQ, mix, gain,
// metering and fades. Scratch buffers and histories live in the active engine.
class TimeEffects {
public:
  TimeEffects();
  ~TimeEffects();
  void prepare(ChainEffect kind, double rate);
  void reset() noexcept;
  void process(juce::AudioBuffer<float>&, const EffectParams&, double hostBpm = 0,
               bool dualMono = false) noexcept;
  bool needsStereoFeed(bool spreadPre) const noexcept;
  static double tailSeconds(ChainEffect kind, const EffectParams&) noexcept;

private:
  struct Engine;
  std::unique_ptr<Engine> engine;
};
