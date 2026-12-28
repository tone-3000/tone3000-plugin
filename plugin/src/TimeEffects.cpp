#include "TimeEffects.h"
#include "ModulationEffects.h"
#include "PitchEffects.h"
#include "ReverbEffect.h"
#include "TapEffects.h"
#include <numbers>
#include <variant>

struct TimeEffects::Engine {
  ChainEffect kind = ChainEffect::none;
  std::variant<TapEffects, ReverbEffect, ModulationEffects, PitchEffects> dsp;

  // Only coupled algorithms need a second instance. Prepare it here so
  // switching the input to Dual Mono never allocates in processBlock.
  std::unique_ptr<Engine> right;
  bool separated = false;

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
  if (engine->kind != kind)
    engine->right.reset();
  engine->kind = kind;
  engine->separated = false;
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
      if (!engine->right)
        engine->right = std::make_unique<Engine>();
      engine->use<PitchEffects>().prepare(kind, rate);
      engine->right->use<PitchEffects>().prepare(kind, rate);
      break;
    case ChainEffect::reverb:
      if (!engine->right)
        engine->right = std::make_unique<Engine>();
      engine->use<ReverbEffect>().prepare(rate);
      engine->right->use<ReverbEffect>().prepare(rate);
      break;
    case ChainEffect::none:
      break;
  }
}

void TimeEffects::reset() noexcept {
  if (!engine)
    return;
  const auto clear = [](auto& dsp) { dsp.reset(); };
  std::visit(clear, engine->dsp);
  if (engine->right)
    std::visit(clear, engine->right->dsp);
}

void TimeEffects::process(juce::AudioBuffer<float>& buffer, const EffectParams& p,
                          double hostBpm, bool dualMono) noexcept {
  if (!engine || !buffer.getNumChannels() || !buffer.getNumSamples())
    return;
  const bool separate = dualMono && buffer.getNumChannels() == 2;
  if (separate != engine->separated) {
    reset();
    engine->separated = separate;
  }
  if (auto* taps = std::get_if<TapEffects>(&engine->dsp)) {
    auto timed = p;
    timed.fxTime = delayTimeMs(p, hostBpm);
    taps->process(buffer, timed, separate);
  } else if (separate && engine->right) {
    // Each side gets its own reverb field or pitch correlation search.
    for (int c = 0; c < 2; ++c) {
      auto* channel = buffer.getWritePointer(c);
      juce::AudioBuffer<float> mono(&channel, 1, buffer.getNumSamples());
      auto& side = c == 0 ? *engine : *engine->right;
      std::visit([&](auto& dsp) { dsp.process(mono, p); }, side.dsp);
    }
  } else {
    auto settings = p;
    if (separate)
      settings.fxStereo = 0;
    std::visit([&](auto& dsp) { dsp.process(buffer, settings); }, engine->dsp);
  }
}

bool TimeEffects::needsStereoFeed(bool spreadPre) const noexcept {
  if (!engine)
    return false;
  // Pitch shifts both sides together. Only Pre can supply two different
  // takes to the shifter before a mono amp.
  if (const auto* pitch = std::get_if<PitchEffects>(&engine->dsp))
    return spreadPre && !pitch->isAtUnison();
  if (const auto* modulation = std::get_if<ModulationEffects>(&engine->dsp))
    return modulation->needsStereoFeed(spreadPre);
  return true;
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
    case ChainEffect::phaser: {
      // Bound the loop by the group delay at the bottom of the sweep.
      const double low = p.fxCentre * std::exp2(-2.0 * p.fxDepth);
      return juce::jmax(1.0, p.fxStages * repeats() / (std::numbers::pi * low));
    }
    case ChainEffect::envelope: {
      const double low = p.fxCutoff * std::exp2(juce::jmin(0.0, double(p.fxRange)));
      return juce::jmax(0.5, -std::log(0.0001) * p.fxResonance / (std::numbers::pi * low));
    }
    case ChainEffect::rotary: return 0.5;
    case ChainEffect::none:
    case ChainEffect::tremolo: return 0.0;
  }
  return 0.0;
}
