#include "TimeEffects.h"
#include "ModulationEffects.h"
#include "PitchEffects.h"
#include "ReverbEffect.h"
#include "TapEffects.h"
#include <variant>

struct TimeEffects::Engine {
  ChainEffect kind = ChainEffect::none;
  std::variant<TapEffects, ReverbEffect, ModulationEffects, PitchEffects> dsp;

  template <typename T>
  T& use() {
    if (auto* existing = std::get_if<T>(&dsp))
      return *existing;
    return dsp.emplace<T>();
  }
};

TimeEffects::TimeEffects() = default;
TimeEffects::~TimeEffects() = default;

void TimeEffects::prepare(ChainEffect kind, double rate) {
  if (kind == ChainEffect::none || !(rate >= 10 && rate <= 768000)) {
    engine.reset();
    return;
  }
  if (!engine)
    engine = std::make_unique<Engine>();
  engine->kind = kind;
  switch (kind) {
    case ChainEffect::delay:
    case ChainEffect::echo:
    case ChainEffect::flanger:
    case ChainEffect::chorus:
      engine->use<TapEffects>().prepare(kind, rate);
      break;
    case ChainEffect::phaser:
    case ChainEffect::tremolo:
    case ChainEffect::rotary:
    case ChainEffect::envelope:
      engine->use<ModulationEffects>().prepare(kind, rate);
      break;
    case ChainEffect::octaver:
    case ChainEffect::harmonizer:
    case ChainEffect::whammy:
      engine->use<PitchEffects>().prepare(kind, rate);
      break;
    case ChainEffect::reverb:
      engine->use<ReverbEffect>().prepare(rate);
      break;
    case ChainEffect::none:
      break;
  }
}

void TimeEffects::reset() noexcept {
  if (engine)
    std::visit([](auto& dsp) { dsp.reset(); }, engine->dsp);
}

void TimeEffects::process(juce::AudioBuffer<float>& buffer, const EffectParams& p, double hostBpm) noexcept {
  if (!engine || !buffer.getNumChannels() || !buffer.getNumSamples())
    return;
  if (engine->kind == ChainEffect::delay || engine->kind == ChainEffect::echo) {
    auto timed = p;
    timed.fxTime = delayTimeMs(p, hostBpm);
    std::get<TapEffects>(engine->dsp).process(buffer, timed);
    return;
  }
  std::visit([&](auto& dsp) { dsp.process(buffer, p); }, engine->dsp);
}

double TimeEffects::tailSeconds(ChainEffect kind, const EffectParams& p) noexcept {
  const auto repeats = [&] {
    const double feedback = std::abs(p.fxFeedback);
    return feedback > 0 ? 1 + std::ceil(std::log(0.0001) / std::log(feedback)) : 1.0;
  };
  switch (kind) {
    case ChainEffect::delay:
    case ChainEffect::echo: {
      // The host can slow down after requesting the tail length.
      const double ms = p.fxSync > 0 && p.fxHost > 0 ? EffectParams::kMaxTime : delayTimeMs(p, 0);
      return 0.001 * (ms + (kind == ChainEffect::echo ? TapEffects::kFlutterMs : 0)) * repeats();
    }
    case ChainEffect::flanger: return 0.001 * TapEffects::kMaxFlangerMs * repeats();
    case ChainEffect::chorus: return 0.001 * TapEffects::kMaxChorusMs * repeats();
    case ChainEffect::reverb: return 0.001 * p.fxPredelay + 0.1 + 1.5 * p.fxDecay;
    case ChainEffect::harmonizer:
    case ChainEffect::octaver:
    case ChainEffect::whammy: return 0.001 * p.fxWindow + 0.05;
    case ChainEffect::phaser: return 1.0;
    case ChainEffect::rotary:
    case ChainEffect::envelope: return 0.5;
    case ChainEffect::none:
    case ChainEffect::tremolo: return 0.0;
  }
  return 0.0;
}
