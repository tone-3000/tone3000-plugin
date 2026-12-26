// Typed chain state (port of chain.ts). Parsed once per revision
// from the backend's `getChainState` var; views read plain structs.
#pragma once

#include <juce_core/juce_core.h>

#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace t3k::ui {

// The lanes of the chain, in signal order: `head` (shared, ahead of a
// branch), the `left` and `right` chains (left alone in mono mode), `tail`
// (shared, after a merge).
enum class ChainSide { head, left, right, tail };
inline constexpr ChainSide kChainSides[] = {ChainSide::head, ChainSide::left, ChainSide::right, ChainSide::tail};
inline constexpr size_t kNumLanes = std::size(kChainSides);
// The two parallel chains.
inline bool isChain(ChainSide side) { return side == ChainSide::left || side == ChainSide::right; }
juce::String toString(ChainSide side);
ChainSide chainSideFromString(const juce::String& s);
// A lane's accessible name. The Left chain is "Chain" while it is the only
// one (mono mode).
juce::String laneName(ChainSide side, bool stereo);

// How a stereo source feeds the chain (see Processor.h, InputMode). `stereo`
// is the natural routing for the chain mode (a mono chain sums L+R; stereo
// chains take one channel each); `dualMono` runs a mono chain once per
// channel (two independent voices); `left` / `right` fold one channel onto
// both. Wire strings: "stereo" / "dual" / "left" / "right".
enum class InputMode { stereo, left, right, dualMono };
juce::String toString(InputMode mode);
InputMode inputModeFromString(const juce::String& s);

enum class EqBandType { lowcut, lowshelf, bell, highshelf, highcut };
juce::String toString(EqBandType type);
EqBandType eqBandTypeFromString(const juce::String& s);

inline constexpr int kEqNumBands = 6;
inline constexpr double kEqMinFreqHz = 20;
inline constexpr double kEqMaxFreqHz = 20000;
inline constexpr double kEqMaxAbsGainDb = 15;
inline constexpr double kEqMinQ = 0.1;
inline constexpr double kEqMaxQ = 10;

struct EqBand {
  EqBandType type = EqBandType::bell;
  double freqHz = 1000;
  double gainDb = 0;
  double q = 1;

  // A bell/shelf at ~0 dB is inert; cuts shape by nature.
  bool isActive() const;
  juce::var toVar() const;
};

// The two type choices a band position allows (first: cut/shelf, last:
// shelf/cut, middle: bell only).
std::vector<EqBandType> eqBandTypeOptions(int index);

struct BlockEqParams {
  bool enabled = false;
  bool pre = false;
  std::vector<EqBand> bands;

  bool isFlat() const;
};

// NAM slimmable-size requests: 0 = lite, 1 = full; >= 0.5 displays as full.
inline constexpr double kSlimSizeLite = 0;
inline constexpr double kSlimSizeFull = 1;
inline bool isSlimSizeFull(double slimSize) { return slimSize >= 0.5; }

// How an IR block runs its file (the processor's `irImage`): in stereo, or
// in mono (the left channel on both sides) and why. Only `stereo` and
// `monoUser` are the user's choice; the rest are the chain's or the rig's.
// `none`: not a loaded IR block.
enum class IrImage { none, stereo, monoUser, monoFile, monoNamAfter, monoStereoChains, monoDualMono, monoOutput };
IrImage irImageFromString(const juce::String& s);

struct BlockParams {
  bool enabled = true;
  bool normalize = true;
  double slimSize = 0;
  double inputGain = 0.5;
  double outputGain = 0.5;
  double mix = 1;
  BlockEqParams eq;
};

struct ToneModelRef {
  int id = 0;
  juce::String name;
  // Local tones only: the stash copy, and the hash of what it plays
  // (ToneIdentity finds the file's TONE3000 tone by it; "" when it has none).
  juce::String modelUrl;
  juce::String contentHash;
};

struct ToneUserRef {
  juce::String username;
  juce::String avatarUrl;
};

// Slim tone projection shipped by native (makeToneSummary in ProcessorChain.cpp).
struct ToneSummary {
  int id = 0;
  juce::String title;
  juce::String format;
  juce::String gear;
  bool local = false;
  juce::String image;       // first image only
  juce::String localImage;  // a local folder's cover image (a file URL)
  // What the tile draws: TONE3000 artwork first, the folder's own otherwise.
  const juce::String& artwork() const { return image.isNotEmpty() ? image : localImage; }
  std::optional<ToneUserRef> user;
  juce::String publishedAt;
  std::vector<ToneModelRef> models;
  int modelsCount = 0;
  int a2ModelsCount = 0;
  int downloadsCount = 0;
  int favoritesCount = 0;
  std::optional<bool> isFavorite;
  juce::String url;

  // Models this plugin loads: A2 for NAM, otherwise models_count.
  int catalogModelCount() const;
  bool isNam() const { return format.equalsIgnoreCase("nam"); }
  // A TONE3000 tone, with a page, counts and a creator: one loaded from the
  // catalog, or local files shown as the tone they match (ToneIdentity gives
  // them its id). `local` says where the models come from; this says what
  // the tone is.
  bool inCatalog() const { return !local || id != 0; }
};

struct ChainItem {
  std::string blockId;
  bool isInsert = true;

  // Tone-block fields (unused for inserts).
  ToneSummary tone;
  int activeModelId = 0;
  bool loaded = false;
  bool loadFailed = false;
  bool modelLoading = false;
  bool irLong = false;
  IrImage irImage = IrImage::none;
  std::optional<double> inputLevelDbu;
  std::optional<double> outputLevelDbu;
  BlockParams params;

  bool isTone() const { return !isInsert; }
};

struct PresetInfo {
  juce::String id;
  juce::String name;
  bool factory = false;
};

struct ActivePreset {
  juce::String id;
  juce::String name;
};

// The rig's routing. A branched rig runs the blocks of `chainHead` once and
// feeds both chains from them; a merged rig joins the chains and runs the
// blocks of `chainTail` on the result. `mono`: the chains are summed to one
// signal at the merge (an amp in the tail, or a mono rig) instead of being
// placed on a stereo bus by the pans.
struct ChainBranch {};
struct ChainMerge {
  bool mono = false;
};

struct ChainState {
  int revision = 0;
  bool canUndo = false;
  bool canRedo = false;
  bool canPasteBlock = false;
  bool atDefault = false;
  // The tone block playing an auditioned tone, while one is up: in a lane
  // like any other, but not part of the chain until it is kept.
  std::string auditionBlockId;
  std::optional<ActivePreset> preset;
  bool stereoEnabled = false;
  ChainSide activeSide = ChainSide::left;
  bool stereoInput = false;
  bool stereoOutput = true;
  bool standalone = false;
  InputMode inputMode = InputMode::stereo;
  // Dual mono actually running (mode selected on a mono chain with a stereo
  // source and a stereo rig). The faceplate shows Balance and the stereo
  // output meter, and dims Spread, while this is set.
  bool dualMonoActive = false;
  // Spread's placement on a mono chain: before the chain (each side of the
  // double runs the chain on its own voice) or after it.
  bool spreadPre = false;
  // An enabled IR block is running in true stereo, so the output is stereo
  // even on a mono chain. The output meter splits while this is set.
  bool stereoIrActive = false;
  // Loudness match: the reference level in LUFS, once the player has set
  // one (the trim and the power are host parameters).
  std::optional<double> matchReference;
  // A/B compare: the selected rig, 0 = A, 1 = B. During staging the
  // other rig is still playing and selecting it cancels the switch.
  int compareSlot = 0;
  bool comparePending = false;
  double namSlimSizeDefault = 0;
  bool multiCore = true;
  double sampleRate = 48000;
  std::vector<ChainItem> chain;
  std::optional<std::vector<ChainItem>> chainRight;
  // The shared lanes; each is empty unless its routing is set.
  std::vector<ChainItem> chainHead, chainTail;
  std::optional<ChainBranch> branch;
  std::optional<ChainMerge> merge;

  // The `{ revision, unchanged: true }` short reply.
  static bool isUnchanged(const juce::var& response);
  static ChainState parse(const juce::var& v);

  const ChainItem* findBlock(const std::string& blockId) const;
  // The auditioning block, if any.
  const ChainItem* auditionBlock() const { return auditionBlockId.empty() ? nullptr : findBlock(auditionBlockId); }
  // The lane holding a block or an empty slot.
  std::optional<ChainSide> sideOf(const std::string& blockId) const;
  // Whether a lane is part of the rig: left always, right in stereo mode, a
  // shared lane while its routing is set.
  bool live(ChainSide side) const;
  // More than one lane is live, so a position needs its lane named.
  bool severalLanes() const;
  // The lane's items (empty for a lane that is not live).
  const std::vector<ChainItem>& lane(ChainSide side) const;
  // Every tone block across the lanes, in signal order.
  std::vector<const ChainItem*> toneBlocks() const;
  // The tone blocks one chain's signal runs through: the head, that chain,
  // the tail. MIDI block-power mappings count positions along it.
  std::vector<const ChainItem*> pathBlocks(ChainSide chain) const;
};

// What the rig puts on the output bus: the one derivation every view uses
// (the processor's BusImage, Processor.h). `spreadEnabled` is the Spread
// power parameter, read live by the view so the plate follows the button
// without waiting for a chain-state pull. A chain merge keeps `twoChains`;
// views that care read `ChainState::merge`.
enum class OutputImage {
  mono,       // one signal on both channels
  spread,     // a mono chain doubled by Spread, on a rig that can play it
  spreadPre,  // the same with Spread before the chain: one voice per side
  twoVoices,  // a mono chain run once per channel (dual mono)
  twoChains,  // stereo chains
};
inline OutputImage outputImage(const ChainState& chain, bool spreadEnabled) {
  if (chain.stereoEnabled) return OutputImage::twoChains;
  if (chain.dualMonoActive) return OutputImage::twoVoices;
  if (!spreadEnabled || !chain.stereoOutput) return OutputImage::mono;
  return chain.spreadPre ? OutputImage::spreadPre : OutputImage::spread;
}

// Payload of `getMeterLevels` (dB, -60 floor).
struct MeterLevels {
  float input[2] = {-60, -60};
  float output[2] = {-60, -60};
  struct Block {
    std::string id;
    float in = -60, out = -60;
    float outLR[2] = {-60, -60};  // `out` per channel
  };
  std::vector<Block> blocks;
  float cpu = 0;
  float correlation = 1;

  static MeterLevels parse(const juce::var& v);
};

struct TunerReading {
  double frequency = 0;
  double confidence = 0;
  double level = -60;

  static TunerReading parse(const juce::var& v);
};

// pollAutoBalance / pollAutoOffset / pollMatchMeasure.
struct AutoMeasureResult {
  // `changed` is the loudness match's alone: the rig moved under the
  // measurement, which was dropped without setting anything.
  enum class State { idle, listening, done, timeout, changed };
  State state = State::idle;
  std::optional<double> matchedDb;
  std::optional<double> matchedMs;
  bool polarityFlipped = false;
  // Loudness match: the level in LUFS (the new reference, or the matched
  // tone's), the trim a match set, and how far under the reference it had
  // to stop (negative: over it, at the end of the trim's range). `clips`:
  // the loudest playing heard is over the ceiling even so.
  std::optional<double> loudness;
  std::optional<double> trimDb;
  std::optional<double> shortDb;
  bool clips = false;
  double progress = 0;

  static AutoMeasureResult parse(const juce::var& v);
};

std::vector<PresetInfo> parsePresetList(const juce::var& v);

}  // namespace t3k::ui
