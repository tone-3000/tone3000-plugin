#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "BlockEq.h"
#include "BlockSpectrum.h"
#include "ChainEffect.h"
#include "ChainOversampler.h"
#include "TimeEffects.h"
#include "IrTail.h"
#include "NamEngine.h"

// Only the string keys are persisted. Give each effect a distinct live
// type so preset staging never reuses a different engine at the same ID.
enum class ChainBlockType { NAM, IR, INSERT, DELAY, ECHO, REVERB, CHORUS, FLANGER, PHASER,
                            TREMOLO, ROTARY, OCTAVER, HARMONIZER, WHAMMY, ENVELOPE };

inline constexpr ChainBlockType effectBlockType(ChainEffect kind) {
  switch (kind) {
    case ChainEffect::delay: return ChainBlockType::DELAY;
    case ChainEffect::echo: return ChainBlockType::ECHO;
    case ChainEffect::reverb: return ChainBlockType::REVERB;
    case ChainEffect::chorus: return ChainBlockType::CHORUS;
    case ChainEffect::flanger: return ChainBlockType::FLANGER;
    case ChainEffect::phaser: return ChainBlockType::PHASER;
    case ChainEffect::tremolo: return ChainBlockType::TREMOLO;
    case ChainEffect::rotary: return ChainBlockType::ROTARY;
    case ChainEffect::octaver: return ChainBlockType::OCTAVER;
    case ChainEffect::harmonizer: return ChainBlockType::HARMONIZER;
    case ChainEffect::whammy: return ChainBlockType::WHAMMY;
    case ChainEffect::envelope: return ChainBlockType::ENVELOPE;
    case ChainEffect::none: break;
  }
  return ChainBlockType::INSERT;
}

inline constexpr ChainEffect chainEffect(ChainBlockType type) {
  for (auto kind : allEffects)
    if (type == effectBlockType(kind))
      return kind;
  return ChainEffect::none;
}

inline bool isEffect(ChainBlockType type) { return chainEffect(type) != ChainEffect::none; }
inline bool isModel(ChainBlockType type) {
  return type == ChainBlockType::NAM || type == ChainBlockType::IR;
}

inline juce::String chainBlockTypeToString(ChainBlockType type) {
  if (type == ChainBlockType::NAM) return "nam";
  if (type == ChainBlockType::IR) return "ir";
  if (type == ChainBlockType::INSERT) return "insert";
  return effectToString(chainEffect(type));
}

inline ChainBlockType chainBlockTypeFromString(const juce::String& s) {
  if (s == "nam") return ChainBlockType::NAM;
  if (s == "insert") return ChainBlockType::INSERT;
  const auto effect = effectFromString(s);
  return effect == ChainEffect::none ? ChainBlockType::IR : effectBlockType(effect);
}

// The lanes of the chain, in signal order: Head, then Left and Right side by
// side, then Tail. Left and Right are the two chains of stereo mode (Left
// alone is the chain in mono mode). Head and Tail are the shared lanes of a
// stereo rig: Head holds the blocks ahead of a branch, which run once and
// feed both chains; Tail holds the blocks after a merge, which both chains
// run through once they have joined. A shared lane holds blocks only while
// its routing is set.
enum class ChainSide { Head, Left, Right, Tail };

constexpr int kNumLanes = 4;
inline constexpr ChainSide kChainSides[kNumLanes] = {ChainSide::Head, ChainSide::Left,
                                                     ChainSide::Right, ChainSide::Tail};
inline int laneIndex(ChainSide side) { return static_cast<int>(side); }
// The other of the two parallel chains (Left / Right only).
inline ChainSide otherSide(ChainSide side) {
  return side == ChainSide::Right ? ChainSide::Left : ChainSide::Right;
}
inline const char* chainSideName(ChainSide side) {
  switch (side) {
    case ChainSide::Head: return "head";
    case ChainSide::Tail: return "tail";
    case ChainSide::Right: return "right";
    case ChainSide::Left: break;
  }
  return "left";
}
// The lane a name from the UI or a snapshot refers to, if it is one.
inline std::optional<ChainSide> chainSideFromName(const juce::String& name) {
  for (const ChainSide side : kChainSides)
    if (name == chainSideName(side))
      return side;
  return std::nullopt;
}
// The child of a ChainSnapshot that stores the lane's blocks.
inline const char* chainSideTreeName(ChainSide side) {
  switch (side) {
    case ChainSide::Head: return "HeadChainBlocks";
    case ChainSide::Tail: return "TailChainBlocks";
    case ChainSide::Right: return "RightChainBlocks";
    case ChainSide::Left: break;
  }
  return "ChainBlocks";
}

// Two ramps cover every discontinuous transition, so none splices the
// waveform (audible click):
//
//  - Wet fade: a block glides its wet mix through bypass (power toggle,
//    block add/removal; see ChainBlock::wetFadeGain), and structural chain
//    edits mute-splice the chain output (reorder, cross-lane move, undo).
//  - Switch ramp: a handover between engines that are both ready, the
//    outgoing one playing and its replacement already built (a preset
//    switch; a model or tone switch inside a block, see
//    ChainBlock::swapWetMuteGain). Nothing is waited on under it, so its
//    two ramps are the whole audible gap: short enough to read as a cut
//    while playing, long enough not to click.
constexpr double kWetFadeSeconds = 0.025;
constexpr double kSwitchFadeSeconds = 0.006;

// Minimum tiles in a row of the chain view, and the free slot a row always
// ends in: the baseline of empty slots TONE3000Processor::normalizeLaneInserts
// keeps in the last lane of each row (see alignLaneLengths for which lanes
// carry it under each routing).
constexpr int kMinLaneSlots = 5;

// IR convolver block size cap. juce::dsp::Convolution's zero-latency engines
// size their FFT partition from ProcessSpec::maximumBlockSize and run a full
// forward + inverse FFT of that size on *every* process() call, however few
// samples it carries. Preparing from the host's promised maximum ties IR CPU
// to a number unrelated to the real callback size: Ardour advertises 8192 to
// every LV2 plugin whatever buffer it actually runs, and one cab IR at
// 64-sample callbacks then costs ~90% of a core instead of ~2%. So the
// convolver's prepared block size is the host's base block *capped* at this
// (irConvolverBlockSizeFor), and the RT path never feeds it more per call
// (processConvolverInChunks). Hosts at or below the cap get a partition of
// their own block size; hosts above it (or over-promising ones) get a 256
// partition and chunked input instead of an oversized FFT per callback.
constexpr int kIrConvolverMaxBlockSize = 256;

// The block size convolvers are prepared with for a chain whose base-rate
// block is `chainBaseBlockSize` frames (TONE3000Processor::chainBaseBlockSize).
inline int irConvolverBlockSizeFor(int chainBaseBlockSize) noexcept {
  return std::min(std::max(chainBaseBlockSize, 1), kIrConvolverMaxBlockSize);
}

// Feed `block` to a convolver prepared via irConvolverBlockSizeFor in pieces
// of at most kIrConvolverMaxBlockSize frames. When the base block is at or
// below the cap this is a single call (the island hands at most the base
// block per callback); above it, the convolver was prepared at the cap and
// the loop keeps every call within what it was prepared for.
inline void processConvolverInChunks(juce::dsp::Convolution& convolver,
                                     const juce::dsp::AudioBlock<float>& block,
                                     IrTail* tail = nullptr,
                                     bool offline = false) {
  const size_t numSamples = block.getNumSamples();
  const bool tailHere = offline || numSamples > IrTail::kMaxThreadedBlock;
  constexpr size_t chunkSize = static_cast<size_t>(kIrConvolverMaxBlockSize);
  for (size_t start = 0; start < numSamples; start += chunkSize) {
    auto chunk = block.getSubBlock(start, std::min(chunkSize, numSamples - start));
    if (tail != nullptr)
      tail->push(chunk, !tailHere);
    convolver.process(juce::dsp::ProcessContextReplacing<float>(chunk));
    if (tail != nullptr)
      tail->addTo(chunk);
  }
}

// Chain block data structure
struct ChainBlock {
  std::string id;  // Chain block UUID
  ChainBlockType type;

  // Per-instance DSP. Only built-in effects own a delay line. Settings travel
  // with the block, while queued audio never enters the clipboard or a preset.
  EffectParams effectParams;
  std::unique_ptr<TimeEffects> effect;
  uint64_t effectGeneration = 0;

  // Tone metadata (full tone JSON stored for complete state persistence)
  int toneId;
  juce::String toneJson;  // Complete tone JSON from TONE3000 API
  int activeModelId;      // Currently active model ID (single source of truth)

  // Parsed-once copy of toneJson (full API payload; model switching needs
  // the model URLs) and the slim projection getChainState ships to the UI
  // (title/images/user/model names only). Both are ref-counted vars, so
  // serializing chain state is O(1) per block instead of a JSON re-parse.
  // Set together wherever toneJson is set; see setToneOnBlock.
  juce::var toneVar;
  juce::var toneSummary;

  // Model cache: stores downloaded model data by model ID
  std::map<int, std::vector<uint8_t>> modelCache;

  // Is this block the given tone's block? A restore keeps a live block (and
  // everything loaded on it) for a snapshot entry with the same id when this
  // holds; insert slots carry no tone.
  bool holdsTone(ChainBlockType otherType, int otherToneId) const {
    return type == otherType && (!isModel(type) || toneId == otherToneId);
  }

  // True when the block's stored tone can still name this model: it is the
  // active model, or the toneVar models array lists it (local tones keep
  // their full list; catalog tones collapse to the active model on every
  // switch, see switchModel). This is the persistence boundary for
  // modelCache: saves embed bytes and restores re-seed them only for
  // referenced models (serializeChainToTree / reconcileChainFromTree).
  // Anything else in the cache is an in-memory audition convenience;
  // persisting those bytes would bloat DAW projects by hundreds of MB
  // (issue #127).
  bool referencesModel(int modelId) const {
    if (modelId == activeModelId)
      return true;
    if (const auto* models = toneVar["models"].getArray())
      for (const auto& model : *models)
        if (static_cast<int>(model["id"]) == modelId)
          return true;
    return false;
  }

  // State flags
  bool loaded;   // True when active model is loaded and ready
  bool enabled;  // True when block is enabled in processing chain

  // True when the last download/prepare of the active model failed (network
  // down, tone3000.com unreachable, bad model data). The UI swaps its loading
  // dots for a retry affordance targeting retryModelLoad. Runtime-only,
  // never persisted; cleared whenever a new load is queued.
  bool loadFailed{false};

  // True while a background download/prepare of the active model is in
  // flight. Split from `loaded` so a model switch/tone swap keeps the
  // previous engine processing (`loaded` stays true) while the replacement
  // downloads; the UI keys its loading affordances off this flag.
  // Runtime-only, never persisted.
  bool modelLoading{false};

  // One-shot: armed by loadTone (Select-flow) so the block's first
  // successful load sets the default mix from the actual model (long IR =
  // half wet, only known once the file arrives). Cleared on first apply;
  // never set by swaps/switches/restores, which keep the user's mix.
  // Runtime-only, never persisted.
  bool applyDefaultMixOnLoad{false};

  // Click-free wet-path fade (audio thread) + swap handshake.
  // `wetFadeGain` multiplies the block's wet mix and is the smoothing path
  // for every transition whose end state is bypass: the audio thread targets
  // it at 1 while the block wants to be heard (`enabled` and no swap
  // pending) and 0 otherwise, so power toggles glide through bypass, fresh
  // blocks fade in from bypass, and removals fade out before detaching.
  //
  // The handshake: another thread raises `swapFadePending` (engine swap,
  // failure drop, removal), the audio thread fades to silence and raises
  // `swapFadeDone`, and the requester then applies its change under the
  // chain lock (see requestSwapFadeAndWait: bounded wait; when no
  // callbacks are running the change applies directly, nothing is audible).
  //
  // Two fade shapes, picked by `swapMuteWet`:
  //  - false (bypass fade): wetFadeGain rides the mix and glides the
  //    post-mix Out Gain to unity in step, so the output crossfades toward
  //    the block's dry input at pass-through level. Right for transitions
  //    that END at bypass (power off, removal, failure drop, fresh-block
  //    fade-in; unity dry is what plays afterwards anyway).
  //  - true (wet mute): engine swaps end back at wet, and their dry input
  //    was never audible; at 100% mix crossfading through it blasts the
  //    un-cabbed/un-ampped signal (a raw amp head into no cab is a loud
  //    bright burst). `swapWetMuteGain` mutes just the wet term over the
  //    switch ramp while the dry share of the user's mix holds steady: the
  //    old engine dips to silence, engines swap, the new one fades in from
  //    silence. wetFadeGain stays at 1 throughout.
  // Both gains are plain multipliers in the mix loop, so the shapes compose
  // (a power toggle mid-swap still glides to bypass through wetFadeGain).
  std::atomic<bool> swapFadePending{false};
  std::atomic<bool> swapFadeDone{false};
  std::atomic<bool> swapMuteWet{false};
  juce::LinearSmoothedValue<float> wetFadeGain;
  juce::LinearSmoothedValue<float> swapWetMuteGain{1.0f};

  // Set by the audio thread when NAM processing throws (the block is disabled
  // in the same breath). The message thread drains it in getChainState and
  // writes the log line there; string building/logging is not RT-safe.
  std::atomic<bool> rtProcessingFailed{false};

  // NAM-specific processing (runs at the chain rate; see ChainDomain.h)
  std::unique_ptr<NamEngine> namEngine;
  juce::LinearSmoothedValue<float> namNormalizationSmoother;

  // IR-specific processing.
  // convolverMono: IR channel 0 loaded with Stereo::no; applies the same (left) kernel to
  //   every audio channel. Always present for a loaded IR; used as the mono fallback.
  // convolverStereo: IR loaded with Stereo::yes; audio ch0 ⊗ IR ch0, audio ch1 ⊗ IR ch1.
  //   Only created when the IR file actually has >= 2 channels (true stereo IR).
  // The convolution engine is picked at load time by IR length: cab IRs use
  // JUCE's uniform zero-latency engine, reverb-length IRs the same for their
  // head plus an irTail for the rest; see prepareBlockModelOffThread.
  std::unique_ptr<juce::dsp::Convolution> convolverMono;
  std::unique_ptr<juce::dsp::Convolution> convolverStereo;
  std::unique_ptr<IrTail> irTailMono, irTailStereo;
  // Convolution always runs at kChainBaseSampleRate: when the chain is
  // oversampled this island decimates the block's wet path to the base rate
  // around the convolver and interpolates back (linear processing gains
  // nothing from oversampling; its CPU scales ~quadratically with the rate).
  // Bypass (zero-cost) at factor 1. See ChainOversampler.h.
  ChainOversampler irBaseRateIsland;
  int irNumChannels{1};  // channels in the loaded IR file (1 or 2)
  // Off: a stereo IR runs its left channel on both sides. Chain state, on by
  // default; inert for mono IRs and NAM blocks.
  bool irStereoEnabled{true};
  // Loaded IR length in base-rate samples (post trim + resample, read off
  // the built engine). Feeds refreshIrTailLength / getTailLengthSeconds so
  // hosts render real reverb tails.
  int irLengthBaseSamples{0};
  // The single cab-like / reverb-like classification. Short = cab-like:
  // -18 dB output pad (spectrally concentrated kernels play back hot at
  // unit energy), 100% default mix. Long = reverb-like: no pad (diffuse
  // kernels sit at ≈ dry level at unit energy), 50% default mix. Decided by
  // the tone's gear when it is unambiguous ("cab" / "space"), else by the
  // kernel length against the cutoff in ProcessorModelLoader.cpp (see
  // irIsLongFor there). Runtime-only: recomputed on every load. Shipped to
  // the UI as `irLong`.
  bool irIsLong{false};
  juce::LinearSmoothedValue<float> irNormalizationSmoother;
  float irNormalizationGainLinear{1.0f};

  // Per-block loudness normalization toggle, NAM only (off = the capture's
  // true level, which is real information; IR normalization is always on
  // because an IR file's absolute level means nothing). On by default; part
  // of the chain state so presets carry their own gain staging. The UI
  // exposes it as an optional (=) header control behind an advanced
  // preference.
  bool normalizeEnabled{true};

  // Per-block NAM A2 size, stored in NAM's own slimmable-size domain (0..1;
  // 0.0 = lite, 1.0 = full, and the tier boundary belongs to the tier above,
  // so 0.5 already selects full). The value feeds
  // NamEngine::setSlimmableSize verbatim. Inert for IR blocks, like
  // normalizeEnabled. Part of the chain state so presets carry each block's
  // size; new blocks start at the machine-wide default
  // (TONE3000Processor::setNamSlimSizeDefault) and setBlockSlimSize retiers
  // the loaded engine in place.
  double namSlimSize{0.0};

  // Per-block controls (normalized 0..1)
  float inputGainNormalized{0.5f};  // 0.5 = unity gain; drives the block harder/softer
  juce::LinearSmoothedValue<float> inputGainSmoother;
  float outputGainNormalized{0.5f};  // 0.5 = unity gain
  juce::LinearSmoothedValue<float> outputGainSmoother;
  float mixNormalized{1.0f};  // 0 = dry, 1 = wet
  juce::LinearSmoothedValue<float> mixSmoother;
  // Fade a stereo return from mid to separate inputs when Pre's NAM voice wakes.
  juce::LinearSmoothedValue<float> fxInputWidth;

  // Per-block meter levels (dB, -60 floor). Written by the audio thread every
  // block, read by the UI via getMeterLevels(). Input is measured post
  // input-gain (what the model actually receives), output post mix + Out
  // Gain. The output is kept per channel (equal on a one-channel lane) so
  // the card can show a stereo IR's two sides.
  std::atomic<float> inputMeterDb{-60.0f};
  std::atomic<float> outputMeterDbL{-60.0f};
  std::atomic<float> outputMeterDbR{-60.0f};

  // Per-block 6-band EQ: on the wet signal after the model by default
  // (before Out Gain and the mix), or between the input gain and the model
  // when its pre flag is on. Flat by default, in which case processing is
  // skipped entirely (single branch per audio block).
  BlockEq eq;

  // Spectrum analyzer for the EQ editor backdrop. Only fed by the audio thread
  // while the UI has this block's EQ view open (atomic enabled flag).
  BlockSpectrum spectrum;

  void resetIr() {
    for (auto* convolver : {convolverMono.get(), convolverStereo.get()})
      if (convolver != nullptr)
        convolver->reset();
    for (auto* tail : {irTailMono.get(), irTailStereo.get()})
      if (tail != nullptr)
        tail->reset();
  }

  ChainBlock(const std::string& blockId, ChainBlockType blockType)
      : id(blockId), type(blockType), toneId(0), activeModelId(0), loaded(false),
        enabled(true) {
    if (isEffect(type)) {
      effectParams = defaultEffectParams(chainEffect(type));
      mixNormalized = defaultEffectMix(chainEffect(type));
      normalizeEnabled = false;
      loaded = true;
    }
  }
};
