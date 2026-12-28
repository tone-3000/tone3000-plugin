#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "NAM/dsp.h"
#include "NAM/get_dsp.h"
#include "NAM/activations.h"
#include "NAM/convnet.h"
#include "NAM/lstm.h"
#include "NAM/util.h"
#include "NAM/wavenet/model.h"
#include "ChainBlock.h"
#include "ChainDomain.h"
#include "ChainHistory.h"
#include "AutoOffset.h"
#include "ChainOversampler.h"
#include "RtWorkerPool.h"
#include "MidiMapper.h"
#include "NoiseGate.h"
#include "LoudnessMatch.h"
#include "PitchShift.h"
#include "ImageGains.h"
#include "Spread.h"
#include "MergeMixer.h"
#include "StereoOffset.h"
#include "PresetManager.h"
#include "TunerDetector.h"

class TONE3000Processor;

class TONE3000Processor : public juce::AudioProcessor,
                          private juce::AudioProcessorValueTreeState::Listener,
                          private juce::AsyncUpdater {
public:
  TONE3000Processor();
  ~TONE3000Processor() override;

  void prepareToPlay(double sampleRate, int samplesPerBlock) override;
  void releaseResources() override;

  bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
  using AudioProcessor::processBlock;

  juce::AudioProcessorEditor* createEditor() override;
  bool hasEditor() const override;

  const juce::String getName() const override;
  double getTailLengthSeconds() const override;

  bool acceptsMidi() const override;
  bool producesMidi() const override;
  bool isMidiEffect() const override;
  // Host program API, backed by the internal preset list. Not cosmetic:
  // this is the only route a MIDI program change can take in a VST3 host
  // (see the HOST PROGRAM API section in ProcessorPresets.cpp).
  int getNumPrograms() override;
  int getCurrentProgram() override;
  void setCurrentProgram(int) override;
  const juce::String getProgramName(int) override;
  void changeProgramName(int, const juce::String&) override;

  void getStateInformation(juce::MemoryBlock& destData) override;
  void setStateInformation(const void* data, int sizeInBytes) override;

  juce::AudioProcessorValueTreeState parameters;

  juce::AudioProcessorValueTreeState& getParameters() { return parameters; }

  // MIDI CC/note → parameter mapping with Learn (see MidiMapper). Fed every
  // processBlock; serializes with plugin state so maps travel with DAW
  // sessions and the standalone's saved session alike.
  MidiMapper midiMapper{parameters};

  // Chain management methods
  // Load a tone into an insert slot. `targetInsertId` is the insert block the
  // user clicked (the UI remembers it across the tone-select flow); the new
  // tone block takes that slot's position. When the id is absent or
  // stale (undone away mid-flow), the active lane's first insert is used.
  std::string loadTone(const juce::String& toneJsonString,
                       const std::string& targetInsertId = {});
  // Load dropped local files (`files` = [{ name, data }], base64 bytes; one
  // entry for a single file, many for a folder) as one tone block, one model
  // per file. `targetInsertId` is either an insert slot (adds, consuming
  // that tile) or an existing tone block (swaps in place). Each file is
  // validated (.nam must be A2, .wav must be real audio) and stashed as a
  // content-addressed copy whose path becomes the model's model_url; then
  // the tone routes through loadTone / swapTone, so downstream behavior
  // (background load, cache, undo, duplication, persistence) is identical
  // to catalog tones. Unlike catalog tones the full model list stays in the
  // stored tone JSON (there is no API catalog to page the others back in
  // from). Returns { blockId } on success or { error } with a user-facing
  // message.
  juce::var loadLocalTone(const juce::String& title, const juce::var& files,
                          const std::string& targetInsertId = {});
  // Path-based sibling of loadLocalTone for files already on disk: the
  // UI's drops and Load File / Load Folder pickers (loadLocalTone's
  // byte-array form is what the DSP tests drive). A
  // directory loads as one multi-model tone by the same rules as a folder
  // drop in the UI: majority extension picks NAM vs IR, capped at 300
  // files / 50 MB each, models in natural name order, title from the
  // folder name. A single file must be .nam or .wav; title is the file
  // name. Same return contract as loadLocalTone.
  juce::var loadLocalTonePath(const juce::File& source, const std::string& targetInsertId = {});

  /** URL sibling of loadLocalTonePath, for the iOS document picker.
      Files chosen from the Files app live outside the app sandbox and are
      readable only through the security scope JUCE's FileChooser bookmarked,
      so the bytes have to come through juce::URL rather than the raw path.
      Takes 1..N URLs because multi-select stands in for the folder route on
      iOS (a security-scoped directory cannot be enumerated through
      juce::URL); see LocalFiles::pick. Same return contract as
      loadLocalTone. Compiled on every platform so the DSP suite can test it;
      only the iOS editor calls it. */
  juce::var loadLocalToneUrls(const juce::Array<juce::URL>& sources,
                              const std::string& targetInsertId = {});
  // Age out local-model stash files unused for a week (runs once per
  // process, off-thread). Called from the constructor.
  static void cleanLocalModelStash();
  // Sweep "*_ir.wav" files leaked into the OS temp dir by older builds (one
  // per IR engine build, never deleted). Runs once per process, off-thread.
  // Called from the constructor.
  static void cleanLeakedIrTempFiles();
  // The sweep itself: deletes "*_ir.wav" files in `tempDir` untouched for
  // over an hour (the age guard protects a concurrent instance's in-flight
  // file). Returns how many files it deleted.
  static int sweepLeakedIrTempFiles(const juce::File& tempDir);
  // Make `dir` a directory this process can write to, healing the one
  // app-data wound we can't chown away: the folder (or a file squatting on
  // its path) existing but not being writable. A sudo'd run of an older
  // script/install-plugin.sh (macOS sudo keeps $HOME) or a restored backup
  // leaves ~/Library/Application Support/TONE3000 root-owned; every settings
  // save and drop-stash write then fails while reads keep working (github
  // issue #76, every drop answering "Couldn't store the dropped file"). Two
  // unprivileged fixes cover it: a folder the user still owns gets its write
  // bits chmod'd back in place (contents stay put); anything else (root
  // owned, or a file squatting on the path) is renamed aside to a
  // "<name>.unwritable" sibling (kept for manual recovery, never deleted)
  // and recreated fresh, the parent folder being the user's own.
  // Returns true when `dir` is a writable directory on exit; failures log
  // their reason. No-op (two stats) on a healthy folder. Run once per
  // process on the app-data root (see the constructor) and defensively from
  // the stash and preset write paths.
  static bool ensureWritableDir(const juce::File& dir);
  // Resolve a persisted local-model `file://` URL to the stash file that
  // actually holds those bytes, given the current stash root. The URL stored
  // in a block's tone JSON is absolute, and that JSON is persisted in
  // presets, DAW/app state and undo snapshots; on iOS the app data
  // container's UUID rotates on every reinstall or app update, so every one
  // of those paths goes stale. Stash names are content hashes in a flat
  // folder, so the file name *is* the stable token: when the stored path no
  // longer exists, the same name under the current root is the same bytes.
  // A stored path that does exist is returned untouched, which is every
  // desktop case (the root never moves there). Empty File for a non-file URL.
  static juce::File resolveLocalModelFile(const juce::File& stashRoot,
                                          const juce::String& modelUrl);
  // Folder artwork (a local tone's `local_image`): the cover image of the
  // folder it was loaded from, kept in the local-model stash as a small
  // JPEG. The tone names its stash copy by URL, like a model_url; presets
  // and project state embed the bytes beside the model bytes, and a restore
  // puts a missing copy back. isLocalArtwork is the one gate on what the
  // stash takes: a JPEG no larger, in bytes or pixels, than an import
  // writes. localArtworkFile is the stash file a stored URL names, an empty
  // File for anything outside the stash.
  static bool isLocalArtwork(const void* data, size_t size);
  static juce::File localArtworkFile(const juce::String& artworkUrl);
  // The file name a URL names, percent-decoded. juce::URL::getFileName returns
  // the raw, still-escaped last path component, so a file picked as
  // "Deluxe Reverb 2.nam" reads back as "Deluxe%20Reverb%202.nam" and would
  // reach the title, the model name and the stash name in that form. Desktop
  // derives names from juce::File and never sees escapes; this keeps the URL
  // path identical.
  static juce::String localFileNameFromUrl(const juce::URL& url);
  // Replace the tone of an existing block in place. Keeps the block's chain
  // position and user params (enabled/gains/mix); the new tone's first model
  // is queued for background loading.
  bool swapTone(const std::string& blockId, const juce::String& toneJsonString);
  // Audition: play a tone in the chain without making it part of the chain
  // (the tone browser's play button). `targetId` is where the tone would
  // land if chosen: an insert slot (the tone plays from a block in that
  // slot) or a tone block (the tone plays in place of that block's own,
  // with the block's params and EQ). Beginning again while one is up
  // re-tones the same block, whatever `targetId` says, so stepping through
  // tones hands over engine to engine like a model switch.
  //
  // The auditioned tone is heard and nothing else: chain snapshots (DAW
  // state, presets, undo history) keep describing the chain as it was, see
  // `committedBlock`. commitAudition makes it the chain's tone, as the one
  // undo step loadTone / swapTone would have recorded; cancelAudition puts
  // the slot or the block's own tone back (its model reloads from the bytes
  // held meanwhile, no network). A whole-chain restore (preset, undo, DAW
  // state) drops an audition in passing. Each returns whether it applied;
  // the audition's block rides getChainState as `auditionBlockId`.
  bool beginAudition(const juce::String& toneJsonString, const std::string& targetId);
  bool commitAudition();
  bool cancelAudition();
  // Best-effort tone metadata re-sync: merge a fresh /tones/{id} API payload
  // into every non-local block holding that tone (every lane). The stored
  // models array is preserved per block (native persists only the active
  // model, and its model_url backs retries/reloads); everything else (title,
  // artwork, counts, url, ...) is taken from the fresh payload. Purely
  // metadata: params, activeModelId and engines are untouched, and no undo
  // step is recorded. The revision only bumps when something actually
  // changed, so an identical payload is a true no-op. Returns whether any
  // block changed.
  bool refreshToneMetadata(const juce::String& toneJsonString);
  // Switch the block's active model. Native only stores the active model, so
  // `modelData` (JSON object with id/name/model_url, paged in from the API by
  // the UI) is required and becomes the tone's new sole stored model.
  bool switchModel(const std::string& blockId, int modelId, const juce::var& modelData);
  // Retry a failed model download (block.loadFailed): clears the flag and
  // re-queues the block's active model through the background loader. The
  // simplest recovery when tone3000.com was unreachable mid-load.
  bool retryModelLoad(const std::string& blockId);
  bool removeChainBlock(const std::string& blockId);
  bool reorderChainBlocks(const std::vector<std::string>& newOrder);
  // Move a block into another live lane ("left", "right", "head", "tail")
  // at the given index: the drag across lanes. Engines move with the block.
  // Empty slots cross lanes only on a routed rig (branched or merged).
  bool moveBlockToChain(const std::string& blockId, const juce::String& side, int index);
  // Clone a tone block (model, EQ, gains, mix, every persisted setting)
  // into `side` at `index` (absolute lane index, inserts included). A clone
  // landing on an insert slot consumes it (paste into an empty tile);
  // anywhere else it splices in like a cross-lane drop. The clone gets a
  // fresh id and its own engines, loaded cache-first from the source's
  // in-memory model bytes (no network). Returns the new id, "" on failure.
  std::string duplicateChainBlock(const std::string& sourceBlockId, const juce::String& side,
                                  int index);
  // In-app block clipboard (Copy on a tone tile / Paste on an insert slot).
  // Copy stores a self-contained snapshot (the serializeBlockSettings tree +
  // the block's in-memory model bytes) on this instance, so paste keeps
  // working after the source block is gone: preset switches, undo, deleting
  // the copied block. Not undoable; bumps the revision so `canPasteBlock`
  // (getChainState) reaches the UI. Returns false for stale/insert ids.
  bool copyChainBlock(const std::string& blockId);
  // Rebuild a block from the clipboard snapshot into `side` at `index` (same
  // landing rules as duplicateChainBlock: an insert slot there is consumed,
  // anywhere else splices in). The paste gets a fresh id and loads its model
  // cache-first from the copied bytes. Returns the new id, "" on failure
  // (empty clipboard, or the right lane while mono).
  std::string pasteChainBlock(const juce::String& side, int index);

  // TONE3000 OAuth access token and the API origin it was issued for
  // (`https://www.tone3000.com`). Updated by the UI after the Select flow and
  // again on every refresh. `fetchModelFromUrl` attaches it as a Bearer header
  // only to URLs on that origin: a preset's `model_url` is untrusted input.
  void setAccessToken(const juce::String& token, const juce::String& apiOrigin);
  juce::String getAccessToken() const;
  // The Bearer header `fetchModelFromUrl` sends to `modelUrl`: empty unless the
  // token is set and the URL starts with `apiOrigin` (or the bare domain of a
  // www origin) followed by a path.
  static juce::String authorizationHeaderFor(const juce::String& modelUrl,
                                             const juce::String& token,
                                             const juce::String& apiOrigin);
  
  // Background loading (called by thread pool jobs)
  void loadToneInBackground(const std::string& blockId, int firstModelId,
                            const juce::String& modelUrl, const juce::String& modelName,
                            ChainBlockType type);
  void switchModelInBackground(const std::string& blockId, int modelId, 
                               const juce::String& modelUrl, const juce::String& modelName);

  // Chain state for the UI. `knownRevision` is the last revision the caller
  // saw (-1 for "give me everything"); when the chain hasn't changed since,
  // a minimal { revision, unchanged: true } object is returned so the UI's
  // poll loop stays cheap.
  juce::var getChainState(int knownRevision) const;
  // Current chain revision, promoting any settled continuous-gesture edit
  // into a real bump first. The UI's ChainStore polls this (an atomic read)
  // and refetches getChainState only when it moved.
  juce::uint32 getCurrentChainRevision() const;
  // Single entry point for all per-block user params. Supported params:
  // "enabled" (0/1), "normalize" (0/1), "inputGain", "outputGain", "mix"
  // (normalized 0..1). Returns false for unknown blocks/params. Continuous
  // params defer their revision bump to the end of the gesture (see
  // deferredRevisionBump) so drag-rate calls never force full chain resyncs.
  bool setBlockParam(const std::string& blockId, const juce::String& param, double value);

  // Per-block NAM A2 size, in NAM's slimmable-size domain (0..1, clamped;
  // 0.0 = lite, 1.0 = full; see ChainBlock::namSlimSize). Chain state like
  // mix or the active model, so presets/undo/duplication carry each block's
  // size. Not routed through setBlockParam because it retiers the block's
  // loaded engine in place: weight swaps are discontinuous and the retier
  // can hold chainMutex through a submodel prewarm, so it mute-splices the
  // chain like a structural edit (processBlock's try-lock keeps the audio
  // thread off the lock while the fade holds). Undoable; no-op sets never
  // dip the audio.
  bool setBlockSlimSize(const std::string& blockId, double slimSize);

  // Per-block stereo/mono choice for a stereo IR (ChainBlock::irStereoEnabled).
  // Chain state, undoable. Rides the chain-edit fade like setBlockSlimSize.
  bool setBlockIrStereo(const std::string& blockId, bool stereo);

  // Default NAM A2 size for newly added blocks (machine-wide user setting,
  // like multi-core), in the same slimmable-size domain. Existing blocks
  // keep their own per-block size; this only stamps blocks as loadTone
  // creates them, so it persists in the shared settings file rather than
  // sessions or presets.
  double getNamSlimSizeDefault() const { return namSlimSizeDefault.load(); }
  void setNamSlimSizeDefault(double slimSize);

  /** True while a chain-edit fade session holds the chain muted (including
      the deferred hold that waits out a restore's background loads). Lets
      tests (which pump audio far faster than the wall clock the release
      waiter runs on) block until the rig is actually audible again. */
  bool isChainEditFadeHeld() const { return chainEditFadePending.load(); }
  /** The mute of the last whole-chain restore (preset switch, undo/redo,
      project restore): how long the output was held silent, request to
      release (-1 before the first one), and whether it was held for models
      loading under it. Each restore logs it as "[ChainEdit] Output muted
      for N ms". */
  struct ChainEditMute {
    int ms = -1;
    bool waitedOnLoads = false;
  };
  ChainEditMute getLastChainEditMute() const {
    return {lastChainEditMuteMs.load(), lastChainEditMuteWaitedOnLoads.load()};
  }

  // Multi-core processing (machine-wide user setting).
  // When on, the chain stage spreads its independent work across the
  // RtWorkerPool realtime threads: in stereo mode the two chains run
  // concurrently (the Right chain on a worker, the Left on the audio
  // thread), and with oversampling active each NAM block's phase instances
  // run concurrently too (see NamEngine). Off = everything runs sequentially
  // on the audio thread. Output is bit-identical either way; the
  // toggle trades single-core headroom for several busy cores, so it
  // persists per machine, never with presets/sessions.
  bool getMultiCoreEnabled() const { return multiCoreEnabled.load(); }
  // `persist` = false skips the settings-file write (tests toggling the
  // scheduling path must not touch the user's machine-wide preference).
  void setMultiCoreEnabled(bool enabled, bool persist = true);

  // Machine-wide defaults for the Plugin Settings parameters that describe
  // the workstation rather than the tone: input calibration (on/off, dBu
  // level) and oversampling (on/off, factor). They stay host parameters, so
  // a project reopens exactly as it was saved and automation keeps working;
  // the shared settings file only seeds a fresh instance (in the
  // constructor, before any host restore, which then wins) and is written
  // when the user changes one of them in Plugin Settings, never from a
  // restore or automation (github issue #66: a new DAW instance came up at
  // the parameter defaults, while the standalone remembered them).
  static bool isMachineDefaultParameter(const juce::String& paramId);
  // Store `paramId`'s current value as the machine default. Ignores ids
  // outside the set above.
  void persistParameterAsMachineDefault(const juce::String& paramId);
  // The two halves over an explicit PropertySet (the settings file in the
  // plugin; a scratch set in tests). Values are stored denormalised (dBu,
  // choice index, 0/1), like preset files, so a range retune can't move them.
  void writeMachineDefaultParameter(juce::PropertySet& settings, const juce::String& paramId) const;
  void applyMachineDefaultParameters(const juce::PropertySet& settings);
  // Tests: construction seeds from the user's real settings file, which
  // would leak a developer's oversampling choice into every DSP test, so the
  // test binary turns the seeding off process-wide and drives the two halves
  // above directly. The same switch keeps a loudness match reference set
  // under test out of that file (see setMatchReference).
  static void disableMachineDefaultParametersForTesting();

  // All meter levels in one call: { input, output, blocks: { id: { in, out } },
  // cpu (0..1 audio-callback load), correlation (-1..1 stereo-image output
  // correlation, from whichever engine the mode runs) }. Levels in dB with a
  // -60 floor. Designed to be polled once per UI frame.
  juce::var getMeterLevels() const;

  // Per-block EQ (wet-only post-model by default, pre-model when its pre flag is on).
  // setBlockEqBand takes { type, freqHz, gainDb, q } for one band, the undo
  // stack's mutation granularity. Band drags defer their revision bump like
  // continuous block params (see deferredRevisionBump).
  bool setBlockEqBand(const std::string& blockId, int bandIndex, const juce::var& bandVar);
  bool setBlockEqEnabled(const std::string& blockId, bool enabled);
  bool setBlockEqPre(const std::string& blockId, bool pre);
  bool resetBlockEq(const std::string& blockId);

  // Per-block spectrum for the EQ editor backdrop. The UI enables a block's
  // analyzer while its EQ view is open and polls getBlockSpectrum (~30 Hz);
  // when disabled the audio thread does no analyzer work for that block.
  bool setBlockSpectrumEnabled(const std::string& blockId, bool enabled);
  juce::var getBlockSpectrum(const std::string& blockId);
  // Editor teardown: one call instead of one per open EQ view.
  void disableAllBlockSpectrums();

  // Stereo mode: the Left and Right chains run side by side.
  void setStereoMode(bool enabled);
  bool isStereoMode() const { return stereoEnabled.load(); }

  // Chain routing: the two chains of a stereo rig can share blocks at
  // either end. The shared blocks live in lanes of their own, so the rig is
  // four lanes in signal order:
  //
  //   Head ──┬── Left ──┬── Tail
  //          └── Right ─┘
  //
  // A branch makes the Head live: its blocks run once and feed both chains.
  // A merge makes the Tail live: the MergeMixer mixes the chains onto one
  // bus and the Tail's blocks run on it (stereo, or mono when a NAM follows;
  // see MergeMixer.h). Branch point and merge point are the boundaries
  // between lanes. They belong to no block and no chain, so nothing an edit
  // does moves or removes them.
  //
  // setChainBranch(side, afterBlockId), "branch here": the blocks of chain
  // `side` up to and including the slot `afterBlockId` become the Head.
  // setChainMerge(side, afterBlockId), "merge here": the blocks of chain
  // `side` after that slot become the Tail.
  // There is one branch and one merge at most, and neither moves: a set
  // call on a rig that already has that routing is rejected. The clear
  // calls return the shared blocks to the chain they were taken from.
  // Routing is set and cleared in stereo mode; each call is one undo step.
  // Mono mode plays the Left path through the same rig, Head → Left → Tail,
  // so only the Right chain drops out.
  bool setChainBranch(const juce::String& side, const std::string& afterBlockId);
  bool clearChainBranch();
  bool setChainMerge(const juce::String& side, const std::string& afterBlockId);
  bool clearChainMerge();

  // How a stereo source feeds the chain(s). Interfaces usually expose stereo
  // pairs (line 1+2) even when only one jack is plugged in, and a DAW's
  // stereo track may carry one guitar or two, so the user picks:
  //  - Stereo (default): the natural routing for the chain mode. Mono chain:
  //    the source is summed to mono, ½(L+R), the same fold a host applies
  //    (a mono source on a stereo track, L == R, passes bit-identically).
  //    Stereo chains: channel 0 feeds the Left chain, channel 1 the Right.
  //  - DualMono: a mono chain runs each channel separately through its own
  //    copy of the chain, as if the same blocks sat in both stereo lanes
  //    (double-tracked guitars through one rig). Doubles the NAM work; with
  //    multi-core the two voices run on separate cores (see NamEngine.h).
  //    Only in effect with a mono chain on a rig that both supplies and
  //    reproduces two channels (dualMonoEngaged); otherwise it behaves as
  //    Stereo, so stereo chains see no difference between the two.
  //  - Left / Right: one channel folded onto both.
  // Set from the faceplate input-mode button (visible only when the source
  // is actually stereo; see stereoInputDetected). Saved with the
  // plugin/session state but not with presets: it's I/O routing, not tone.
  enum class InputMode { Stereo = 0, Left = 1, Right = 2, DualMono = 3 };
  void setInputMode(InputMode mode);
  InputMode getInputMode() const { return static_cast<InputMode>(inputMode.load()); }
  // Unknown strings (including "dual" read by an older build, which
  // doesn't reach here) fall back to Stereo.
  static InputMode inputModeFromString(const juce::String& s) {
    if (s == "left") return InputMode::Left;
    if (s == "right") return InputMode::Right;
    if (s == "dual") return InputMode::DualMono;
    return InputMode::Stereo;
  }
  static juce::String inputModeToString(InputMode mode) {
    switch (mode) {
      case InputMode::Left: return "left";
      case InputMode::Right: return "right";
      case InputMode::DualMono: return "dual";
      case InputMode::Stereo: break;
    }
    return "stereo";
  }
  // Modes that keep both source channels distinct (no fold onto one
  // channel). A branched chain has a single mono source, so these are the
  // modes it rejects (see setChainBranch).
  static bool isStereoFeed(InputMode mode) {
    return mode == InputMode::Stereo || mode == InputMode::DualMono;
  }

  // Where Spread sits on a mono chain (see plugin/docs/stereo-image.md):
  //  - Post (default): after the chain. One amp, doubled.
  //  - Pre: before it. The dry and the lagged copy of the instrument each
  //    run the whole chain on their own voice, so the amp reacts to two
  //    takes. Needs only a stereo output, not a stereo source.
  // Chain routing, like the chain mode: it travels with the chain snapshot
  // (presets, undo, session state) and moves the NAM voice requirement, so a
  // change rebuilds the engines under the chain-edit mute.
  void setSpreadPre(bool pre);
  bool isSpreadPre() const noexcept { return spreadPre.load(std::memory_order_relaxed); }

  // True while dual mono is actually in effect: the mode is selected, the
  // chain is mono, and the rig both supplies and reproduces two channels.
  // Atomics only, so the audio thread and getChainState can both ask.
  bool dualMonoEngaged() const noexcept {
    return getInputMode() == InputMode::DualMono &&
           !stereoEnabled.load(std::memory_order_relaxed) &&
           stereoInputDetected.load(std::memory_order_relaxed) &&
           stereoOutputDetected.load(std::memory_order_relaxed);
  }
  // Diagnostics (the DSP tests pin the voice-count transitions): the voice
  // count of a *loaded* NAM block's engine, 1 or 2 (see NamEngine.h); 0 for
  // an unknown id, a non-NAM block, or a block still loading.
  int namEngineVoiceCount(const std::string& blockId) const;

  // Editor window scale, 1.0 = the 1024x578 design size. Written by the
  // editor whenever it is resized and read back when a new editor opens, so
  // the chosen size survives editor teardown. Saved with the plugin/session
  // state but deliberately not with presets: window size is a workstation
  // preference, not tone. Atomic: hosts may call get/setStateInformation off
  // the message thread.
  std::atomic<double> editorScale{1.0};

  // Design px the user's window is taller than the design box at that scale
  // (the content column stretches by it; see ui/core/WindowFit.h).
  // Persisted with editorScale so the window reopens at the shape it was
  // left in. 0 = the design's own aspect.
  std::atomic<int> editorStretch{0};

  // Extra window height (design px) for persistent chrome strips, currently
  // just the hint bar. Persisted like editorScale so the next editor opens at
  // the height the UI's first paint will actually need, instead of growing a
  // beat after launch. Dynamic strips (the standalone banner) are excluded.
  // Default 36 = the hint bar, which the UI shows by default: a fresh insert
  // then opens at its final height and never asks the host to resize. Some
  // hosts (LUNA) grant a post-open grow without re-laying-out their own
  // plugin-window chrome, which visibly misplaces it.
  std::atomic<int> editorExtraHeight{36};

  // Which lane loadTone falls back to ("left"/"right") when no valid target
  // insert id is supplied. The UI sets it when an Add starts, so a tone
  // picked later lands in the lane the user was working in. Not a view mode
  // and not part of undo history.
  void setActiveEditChain(const juce::String& side);
  // Swap the Left and Right chains wholesale (stereo mode only). Undoable.
  bool swapChains();

  // Undo/redo over chain edits (structure, tones, params, EQ, stereo mode).
  // Snapshot-based: every mutator captures the pre-mutation chain settings
  // (see ChainHistory); undo/redo restore by reconciling against the live
  // chains so loaded engines are reused whenever the tone/model still match.
  // Both return false when there is nothing to undo/redo.
  bool undoChain();
  bool redoChain();

  // Internal presets (ProcessorPresets.cpp).
  // A preset = chain snapshot (with embedded model bytes, so it loads
  // offline) + the faceplate parameter values (kPresetParameterIds). The
  // active preset { id, name } rides getChainState; it only ever changes
  // together with a revision bump. Preset files live in the shared user
  // presets folder (see PresetManager).
  juce::var getPresetList() const;    // { presets: [{ id, name, factory }] }
  juce::var savePreset(const juce::String& name);  // { id, name } or void var on failure
  bool loadPreset(const juce::String& presetId);   // undoable (chain part)
  bool renamePreset(const juce::String& presetId, const juce::String& newName);
  bool deletePreset(const juce::String& presetId);
  // Move a preset by `delta` steps within its browser section (negative =
  // earlier). The custom order is user-facing truth: prev/next stepping and
  // MIDI program-change numbers follow it (see loadPresetAtIndex).
  bool movePreset(const juce::String& presetId, int delta);
  // Back to the factory-default state: empty mono chain, every preset-managed
  // faceplate parameter at its default, no active preset. One undoable step,
  // mute-spliced like a preset load. Returns false (leaving the audio
  // untouched) when the state is already at default.
  bool resetToDefault();

  // Where user presets are saved (Settings > Presets opens it).
  juce::File getUserPresetsDir() const { return presetManager.userPresetsDir(); }
  PresetManager presetStoreForTransfer() const { return presetManager; }
  void presetsImported();

  // Re-root the internal preset store at an explicit directory (tests use a
  // temp dir so preset/program behavior can be driven without touching the
  // user's shared preset folder; see PresetManager's baseDir constructor).
  // Message thread only, before any preset call.
  void setPresetStoreForTesting(const juce::File& baseDir) {
    presetManager = PresetManager(baseDir);
    hostProgramInfoCache.clear();
  }

  // Tuner: enabled by the UI while the tuner screen is visible. Reads the raw
  // (pre-gain, pre-gate) input so gating never starves the pitch detector.
  // Closing the tuner also clears the mute, so the output can't stay silenced
  // once the screen that offers the toggle is gone.
  void setTunerEnabled(bool enabled) {
    tuner.setEnabled(enabled);
    if (!enabled) tunerMuted.store(false);
  }
  // Silences the output (faded) while the tuner screen is open; no effect otherwise.
  void setTunerMuted(bool muted) { tunerMuted.store(muted); }
  juce::var getTunerReading() { return tuner.getReading(); }

  // Auto balance: one-shot chain energy match.
  // startAutoBalance() arms a "listening" measurement: the audio thread
  // accumulates the raw chain outputs' energy (pre-balance, pre-pan, so the
  // result is the chains' true mismatch at any pan position; silence-gated)
  // until ~2 s of real signal has been heard, then pollAutoBalance()
  // (called from the message thread by the UI's poll loop) maps the measured
  // dB difference onto the outputBalance parameter (host-automatable, so
  // undo/presets come free).
  // One-shot measurement of real playing is the industry norm here:
  // continuous AGC fights the player's dynamics, and an injected noise burst
  // is both audible and unrepresentative for nonlinear amp chains.
  void startAutoBalance();
  void cancelAutoBalance();
  juce::var pollAutoBalance();  // { state: "idle"|"listening"|"done"|"timeout", matchedDb? }

  // Auto align: probe-based chain time alignment (stereo chain mode). One
  // press drives both chains with an identical internal sweep, output muted
  // for under half a second, and measures the inter-chain lag and relative
  // polarity to sub-sample precision; see AutoOffset.h for the rationale
  // and threading model. pollAutoOffset() runs the analysis and applies the
  // result (align offset + power, polarity flip) when it's trustworthy.
  void startAutoOffset();
  void cancelAutoOffset();
  juce::var pollAutoOffset();  // { state: "idle"|"listening"|"done"|"timeout", matchedMs?, polarityFlipped?, progress? }

  // Loudness match: level the plugin's actual output from one tone to the
  // next (LoudnessMatch.h; plugin/docs/loudness-match.md). Opt-in, in two
  // steps that share one measurement of real playing:
  //  - Reference: the perceptual loudness (LUFS) of the tone playing now,
  //    as heard, becomes the level every later match aims for.
  //  - Match: the tone playing now is measured the same way and the
  //    matchTrim parameter is set to the static gain that lands it on the
  //    reference, held back where that gain would clip. matchEnabled is
  //    switched on with it.
  // Both parameters are host parameters and tone state: a preset carries
  // its trim, so matched presets come up level. The reference is the
  // player's listening level, not tone: it is saved with the project and as
  // the machine-wide default, never with a preset.
  enum class MatchMeasure { Reference, Match };
  // Arms the measurement (restarting one in flight, of either kind). False,
  // doing nothing, when there is nothing sound to measure: a Match with no
  // reference to aim for, a model or a staged switch still loading (the rig
  // about to be heard is not the one playing), or an offline render (a
  // bounce must not move parameters). Message thread.
  bool startMatchMeasure(MatchMeasure kind);
  void cancelMatchMeasure();
  // Message thread (the UI's poll); a finished measurement is applied here,
  // to the rig it was taken from: if the chain or any parameter moved since
  // it was armed (a tone swapped, Output raised before the result was
  // collected), or the host went offline, the measurement is dropped and
  // nothing is set.
  // { state: "idle"|"listening"|"done"|"timeout"|"changed",
  //   kind: "reference"|"match", progress?,
  //   loudness? (LUFS: the new reference, or the matched tone's), trimDb?,
  //   shortDb? (> 0: left that far under the reference),
  //   limit?: "headroom"|"range",
  //   lowHeadroom?: true (over the advisory ceiling), clips?: true (over full scale) }
  juce::var pollMatchMeasure();
  // The reference in LUFS; empty until one is set.
  std::optional<double> getMatchReference() const;
  // Set or clear it. `persist` also stores it as the machine-wide default
  // new instances start from (a restore passes false: only the player's own
  // choice is a default). A value outside what a loudness can be clears it.
  void setMatchReference(std::optional<double> lufs, bool persist = true);
  // The machine default over an explicit PropertySet, like
  // writeMachineDefaultParameter; applyMachineDefaultParameters reads it.
  void writeMatchReferenceDefault(juce::PropertySet& settings) const;

  // A/B compare: two slots, each a whole rig (the chain with its model
  // bytes and every preset-managed parameter, the match trim among them, so
  // two matched rigs flip at equal level). The live rig is always one of
  // them. A toggle switches to the other through the staged preset switch
  // (engines built while the current rig keeps playing, one short mute for
  // the splice); the rig being left is stored in its slot under that mute,
  // and only if it was touched since the slot last held it, so flipping
  // back and forth copies nothing. The first toggle has no other rig to
  // switch to: it stores the rig as it stands and makes the other slot the
  // live one, silently, so "B" starts as "A" and is where the next edits go.
  // A toggle while a switch is still building stands that switch down. In
  // memory only: never saved, and dropped by a project restore. Message
  // thread.
  void toggleCompareSlot();

  // Location of the on-disk diagnostic log. Single source of truth shared by the
  // FileLogger setup and the UI's "copy/reveal logs" actions so they never drift.
  // macOS: ~/Library/Logs/TONE3000/TONE3000.log, Windows: %APPDATA%/TONE3000/TONE3000.log
  static juce::File getLogFile();

  // Location of the shared machine-wide settings file (multi-core, the
  // default A2 size, the machine-default parameters), in the app-data root
  // (AppData.h). Logged once at startup (see the constructor) so a "settings
  // don't persist" report can be diagnosed straight from the log instead of
  // guessed at.
  static juce::File getSettingsFile();

  // PropertiesFile options for the native UI's per-machine preferences
  // (hint bar, PC numbers, cached session...); see plugin/ui/services/UiPrefs.h.
  static juce::PropertiesFile::Options uiPreferencesOptions();

private:
  // One lane of blocks. `lanes` (declared below) holds one per ChainSide.
  using Lane = std::vector<std::unique_ptr<ChainBlock>>;

  // Helper methods
  // Attenuation-only unit-energy gain for an IR file, matched to what the
  // convolver actually runs (rate-corrected, same length cap). `maxIrFileSamples`
  // is in the file's own sample rate, like the cap passed to loadImpulseResponse.
  float computeIrNormalizationGain(const juce::File& irFile, size_t maxIrFileSamples);
  juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
  
  // Tone loading helpers
  std::vector<uint8_t> fetchModelFromUrl(const juce::String& modelUrl);
  // Cache-hit loads bypass fetchModelFromUrl, so this keeps the stash
  // honest for local models: recreates a missing stash copy from the cached
  // bytes and re-stamps an existing one's mtime (the GC's liveness signal).
  void refreshLocalStashCopy(const juce::String& modelUrl, const std::vector<uint8_t>& bytes);
  // Keeps `jpeg` in the stash under its content hash and returns that
  // copy's URL; "" when the bytes are not artwork (isLocalArtwork) or the
  // stash can't be written.
  juce::String stashLocalArtwork(const std::vector<uint8_t>& jpeg);
  // Shared tail of loadLocalTone / loadLocalTonePath: dedupe the stashed
  // models by content id, synthesize the local tone JSON, and route it
  // through swapTone (existing tone tile) or loadTone (insert slot). A
  // folder load passes its `folder`, whose cover image becomes the tone's
  // artwork.
  juce::var finishLocalToneLoad(const juce::String& title,
                                const juce::Array<juce::var>& stashedModels,
                                const juce::String& firstError, int fileCount,
                                const std::string& targetInsertId, const juce::File& folder = {});

  /** Largest frame count the chain stage can see per boundary callback at the
      base rate: the host max block size converted to 48 kHz frames (and never
      below the host size, so the direct 48k path is covered too). Floors at 1
      to avoid prepare(0). */
  int chainBaseBlockSize() const noexcept;

  /** Largest frame count the chain domain can see per callback: the base
      block size times the current oversampling factor. */
  int chainDomainBlockSize() const noexcept;

  /** The block size IR convolvers are prepared with right now: the base
      block capped at kIrConvolverMaxBlockSize (see ChainBlock.h). */
  int irConvolverBlockSize() const noexcept {
    return irConvolverBlockSizeFor(chainBaseBlockSize());
  }

  /** The effective chain rate: kChainBaseSampleRate × oversampling factor.
      Safe from any thread (the factor is atomic; it only changes inside the
      full re-prepare paths, never under the audio thread's feet). */
  double chainSampleRate() const noexcept {
    return kChainBaseSampleRate * chainOversampleFactor.load(std::memory_order_relaxed);
  }

  struct PreparedBlockModel {
    bool success = false;

    // The chain-domain block size the engines were prepared for. Prepares can
    // race prepareToPlay at startup (restore-time loads run first), so the
    // apply step re-prepares when this is smaller than the live domain size.
    // (An oversampling *factor* change in flight is handled separately: NAM
    // engines carry their phase count and get re-queued by the apply step;
    // IR convolvers are rate-independent and always built at the base rate.)
    int preparedBlockSize = 0;

    // The block size the convolvers were prepared with (irConvolverBlockSize
    // at prepare time). The apply step re-prepares them when the live value
    // differs: a restore-time load sees the 4096 default before prepareToPlay
    // reports the real host block, and would otherwise sit at the cap on a
    // host that really runs 64.
    int preparedIrBlockSize = 0;

    std::unique_ptr<NamEngine> namEngine;

    std::unique_ptr<juce::dsp::Convolution> convolverMono;
    std::unique_ptr<juce::dsp::Convolution> convolverStereo;
    std::unique_ptr<IrTail> irTailMono, irTailStereo;
    int irNumChannels = 1;
    int irLengthBaseSamples = 0;  // base-rate kernel length (tail reporting)
    // Kernel length vs the short/long cutoff. The block's classification
    // (ChainBlock::irIsLong) is settled at apply time, where the tone's gear
    // can override this; see irIsLongFor in ProcessorModelLoader.cpp.
    bool irIsLongByLength = false;
    float irNormalizationGainLinear = 1.0f;
  };

  /** CPU/file heavy; call without holding `chainMutex`. NAM engines come out
      at the given slimmable size (the callers read it off the block, so the
      tier selection and prewarm run out here instead of under the apply
      lock). */
  PreparedBlockModel prepareBlockModelOffThread(ChainBlockType type, const std::vector<uint8_t>& modelData,
                                                const juce::String& filename, double namSlimSize);
  /** Short path under `chainMutex` only: swaps the new engines onto `block`
      and stamps `newType` (a tone swap may change the block's type; the old
      engine kept processing under the old type until this moment). The
      block's *old* engines end up back in `prepared`; the caller must let
      `prepared` die *after* releasing the lock, because engine destructors
      (NAM graphs, convolution state) are far too heavy to run while the audio
      thread may be blocked on chainMutex. */
  void applyPreparedModelToChainBlock(ChainBlock& block, ChainBlockType newType,
                                      PreparedBlockModel& prepared);

  /** Ask the audio thread to glide `blockId`'s wet path down to silence,
      then wait (bounded) for the fade, so the caller's change (engine swap,
      failure drop, block removal) never splices the waveform (audible
      click). `muteWetOnly` picks the fade shape (see ChainBlock.h): false
      crossfades the output toward the block's dry input, right when the
      change ENDS at bypass (removal, failure drop); true mutes just the wet
      term while the dry share of the user's mix holds, right for engine
      swaps, whose dry input was never audible (at 100% mix the bypass fade
      would blast the un-processed signal, e.g. a raw amp head with no cab).
      Returns immediately when the block isn't audibly processing or no
      audio callbacks are running (the change is inaudible then anyway).
      Must be called WITHOUT holding chainMutex. */
  void requestSwapFadeAndWait(const std::string& blockId, bool muteWetOnly = false);

  /** Same idea for structural edits that can't be expressed as one block's
      wet fade (reorder, cross-lane move): glide the whole chain output to
      silence and wait (bounded) so the edit splices in silently. The caller
      clears `chainEditFadePending` afterwards to glide back; use the
      ChainEditFade RAII below. Must be called WITHOUT holding chainMutex. */
  void requestChainEditFadeAndWait();

  /** Deferred release of the chain-edit fade for whole-chain restores
      (preset load, undo/redo): a restore queues its blocks' engines on the
      background loader, so releasing the mute at scope exit plays the raw
      dry input at full level for the whole reload window, the "preset
      switch pop". This instead keeps the chain muted until no block is
      `modelLoading` anymore (or a bounded cap expires; a network fetch
      shouldn't hold the rig silent), then glides back in on the ready rig.
      Called via ChainEditFade::releaseWhenChainLoadsSettle. */
  void releaseChainEditFadeWhenLoadsSettle();

  /** RAII wrapper for the chain-edit fade: fades the chain output to silence
      on construction, lets it glide back on scope exit (after the mutation,
      including early-error returns). Restores that queue background model
      loads call releaseWhenChainLoadsSettle() instead, handing the release
      to a background waiter that holds the mute until the loads land. */
  struct ChainEditFade {
    /** `rampSeconds` is the length of both glides, down and back up. */
    explicit ChainEditFade(TONE3000Processor& proc, double rampSeconds = kWetFadeSeconds)
        : p(proc) {
      // Newer fade session: any deferred waiter still in flight stands down
      // (its generation is stale); this fade owns the release now.
      p.chainEditFadeHoldGeneration.fetch_add(1);
      p.chainEditFadeSeconds.store(static_cast<float>(rampSeconds));
      p.chainEditFadeStartMs.store(juce::Time::getMillisecondCounter());
      p.requestChainEditFadeAndWait();
    }
    ~ChainEditFade() {
      if (!deferred)
        p.chainEditFadePending.store(false);
    }
    void releaseWhenChainLoadsSettle() {
      deferred = true;
      p.releaseChainEditFadeWhenLoadsSettle();
    }
    TONE3000Processor& p;
    bool deferred{false};
  };

  /** True while the audio thread is actively receiving callbacks (updated
      every processBlock). The fade handshakes skip their bounded waits when
      audio is stopped: nothing is audible, and blocking a click gesture on
      the message thread for the full timeout would feel sluggish. */
  bool isAudioActive() const {
    return juce::Time::currentTimeMillis() - lastAudioCallbackMs.load() < 150;
  }

  // Run one lane (the per-block loop) over the supplied working buffer. The
  // buffer may have 1 channel (one chain of stereo mode) or 1-2 channels
  // (mono mode, or the tail's bus). All per-channel work is keyed on
  // buffer.getNumChannels(). Runs inside the chain domain (the chain rate; see
  // ChainDomain.h). Must be called while holding `chainMutex`.
  // Each lane blends against its own dry-copy scratch (laneDryScratch), so
  // lanes never share mutable state and the two chains can run concurrently.
  // When a NAM follows in a later lane (namFollows) every NAM here is
  // mid-chain and takes the calibrated hand-off, so parallel paths reach
  // the next NAM under the same level convention.
  void processLane(ChainSide side, juce::AudioBuffer<float>& buffer);

  // Run the two chains, Right on an RtWorkerPool thread and Left on the
  // calling (audio) thread, when this callback forked (rtParallelLanes);
  // strictly sequentially otherwise. The chains are disjoint by
  // construction (different Lane, buffer and scratch), so both schedules
  // produce bit-identical output. Caller holds chainMutex; the worker
  // inherits that protection because it runs entirely inside this call.
  void processChainPair(juce::AudioBuffer<float>& leftBuffer,
                        juce::AudioBuffer<float>& rightBuffer);

  // The whole chain stage at the chain rate: the lanes in signal order (see
  // SharedLane below) over the given channel pointers. Called either directly (48k host)
  // or as the boundary resampler's encapsulated callback. `inputs`/`outputs`
  // both carry 2 pointers (on a mono host buffer the second one is the
  // scratch channel); processing is in place on `outputs` after an
  // input→output copy (skipped when they alias). Caller holds `chainMutex`.
  void processChainStage(float** inputs, float** outputs, int numFrames);

  // The post-chain stereo image at the host rate, over the two chain output
  // channels the stage above produced (`chR` is the scratch channel on a
  // mono host buffer): the mode's image engine (Spread / Align), the
  // auto-balance and auto-align taps, then the balance/pan matrix, which
  // becomes a mono fold when stereo chains run on a rig that can't
  // reproduce stereo (`stereoRig` false: mono bus, or a one-channel
  // standalone output device). Called once per chain-stage slice so the
  // fold stays correct even when a host exceeds its promised block size;
  // every processor it touches is a streaming engine, so slicing is
  // transparent. Caller holds `chainMutex` (it runs inside the chain-stage
  // slice loop).
  void processImageStage(float* chL, float* chR, int numFrames, bool stereoRig);

  // What the chain stage leaves on the two chain channels: the one answer
  // the image stage, and prepareToPlay's priming of it, work from.
  enum class BusImage {
    Mono,       // one signal on both channels (a stereo IR may still image it)
    Spread,     // a mono chain that Spread doubles after the chain
    TwoVoices,  // a mono chain run once per channel (see rtTwoVoices)
    TwoChains,  // stereo chains, unmixed
    Merged,     // stereo chains already mixed at a chain merge (MergeMixer)
  };
  // `spreadOn`: Spread is powered on a rig that can reproduce its double.
  // Two voices already are two real channels, so they outrank it.
  static BusImage resolveBusImage(bool stereoChains, bool merged, bool twoVoices,
                                  bool spreadOn) noexcept {
    if (stereoChains)
      return merged ? BusImage::Merged : BusImage::TwoChains;
    if (twoVoices)
      return BusImage::TwoVoices;
    return spreadOn ? BusImage::Spread : BusImage::Mono;
  }
  // The image matrix's target gains for a bus image on this rig, from the
  // cached balance / pan / solo / polarity parameters (see imageMatrixGains).
  ImageGains imageStageGains(BusImage image, bool stereoRig) const noexcept;

  // Prepare every engine in a chain for the current chain rate (see
  // chainSampleRate) and chain-domain block size. Holds no lock.
  void prepareChain(std::vector<std::unique_ptr<ChainBlock>>& blocks);

  // (Re)design one block's rate-dependent linear stages (EQ biquads, spectrum
  // analyzer) for the current chain rate. prepareChain covers the blocks that
  // exist when the chain domain moves (prepareToPlay, oversampling changes);
  // every path that brings a tone block into the chain mid-session must call
  // this as well, or the block's EQ runs coefficients designed for the
  // default 48 kHz inside an oversampled chain and every band lands at
  // freq × factor (issue #212). Resets the filters' state and the analyzer's
  // history. Caller holds chainMutex.
  void prepareBlockForChainRate(ChainBlock& block);

  // Recompute the longest loaded IR across all lanes into irTailBaseSamples
  // (base-rate samples; IRs always convolve at the base rate, see
  // ChainBlock::irBaseRateIsland). Called wherever the set of live IR engines
  // can change: model apply, block removal, snapshot restore. Caller must
  // hold chainMutex; getTailLengthSeconds reads the atomic lock-free.
  void refreshIrTailLength();
  std::atomic<int> irTailBaseSamples{0};

  // The chain the UI edits/adds to right now (Left in mono mode, or the active side in stereo).
  std::vector<std::unique_ptr<ChainBlock>>& activeChain();

  // Enforce a lane's baseline of empty slots after any structural change:
  // insertCount == max(kMinLaneSlots - `slotsBefore` - toneCount, 1), so a
  // lane always shows at least kMinLaneSlots columns and ends in a free
  // slot. `slotsBefore` is what the lane already has to its left on screen
  // (the head, for the chains; head and chains, for the tail). Shortfalls append fresh
  // placeholders (UUID ids) at the end; overshoot trims inserts from the end
  // so slots the user positioned earlier in the lane stay put. Inserts own
  // no engines, so add/remove is trivially cheap. Caller holds chainMutex.
  void normalizeLaneInserts(Lane& l, int slotsBefore = 0);

  // Post-structural-change bookkeeping: give every lane its shape for the
  // routing (see the definition). Caller holds chainMutex.
  void alignLaneLengths();

  // Find a block by id across all lanes (ids are globally unique). Returns nullptr if absent.
  ChainBlock* findBlockById(const std::string& blockId);

  // Shared tail of duplicateChainBlock/pasteChainBlock: land a freshly built
  // tone block in `side` at `index` (an insert slot there is consumed,
  // anywhere else splices in), restore the lane invariants, bump the revision
  // and queue the block's active model (cache-first). Returns the block's id.
  // Caller holds chainMutex and has already recorded history.
  std::string landToneBlock(std::unique_ptr<ChainBlock> block, const juce::String& side,
                            int index);

  // The lane an edit call names ("left" / "right" / "head" / "tail"), or
  // nullptr when that lane is not live: Right needs stereo mode, the head an
  // active branch, the tail an active merge. Anything unrecognized is Left.
  // Caller holds chainMutex.
  Lane* editableLane(const juce::String& side);
  // Whether a lane is part of the rig right now: Left always, Right in
  // stereo mode, a shared lane while its routing is set.
  bool laneLive(ChainSide side) const;
  // The lane a new tone lands in: the one the UI armed, while it is live.
  ChainSide activeEditSide() const;

  // State (de)serialization helpers.
  // serializeBlockSettings/applyBlockSettings cover everything user-editable
  // on a block (identity, tone refs, gains, mix, EQ): the single source of
  // truth shared by plugin state persistence and undo/redo snapshots. Model
  // bytes are only included when `includeModelData` is set (project files).
  static juce::ValueTree serializeBlockSettings(const ChainBlock& block);
  void applyBlockSettings(ChainBlock& block, const juce::ValueTree& blockState);
  // Set a block's tone identity in one place: raw JSON, parsed var, and the
  // slim UI summary (see makeToneSummary) always stay in sync.
  static void setToneOnBlock(ChainBlock& block, int toneId, const juce::String& toneJson,
                             const juce::var& parsedTone);
  // Slim tone projection for getChainState: the UI renders only
  // id/title/format/gear/first image/user/model names/share url; shipping
  // the full API payload (model URLs, tags, counts...) per block per sync is
  // waste.
  static juce::var makeToneSummary(const juce::var& toneVar);
  void serializeChainToTree(const std::vector<std::unique_ptr<ChainBlock>>& blocks,
                            juce::ValueTree& chainState, bool includeModelData) const;

  // The audition in progress, if any (see beginAudition). `committed` is
  // what the chain holds at the auditioning block's position as far as
  // everything but the audio goes: the insert slot the audition took, or
  // the tone block as it was (settings, tone and model bytes on a block of
  // its own, no engines). Null when the lane had no free slot to take.
  // Guarded by chainMutex.
  struct Audition {
    std::string blockId;
    std::unique_ptr<ChainBlock> committed;
  };
  std::optional<Audition> audition;
  // The block a snapshot stores for `live`: itself, or what an audition
  // stands in for at its position (null: nothing). Caller holds chainMutex.
  const ChainBlock* committedBlock(const ChainBlock& live) const;
  // `block`'s settings, tone and model bytes moved onto a block of its own:
  // what an audition in place of its tone keeps of it.
  std::unique_ptr<ChainBlock> detachCommittedTone(ChainBlock& block);
  // Everything loadTone / swapTone / beginAudition need from a raw tone JSON
  // string, and the two things they do with it (ProcessorChain.cpp).
  struct ParsedTone;
  static ParsedTone parseToneForLoading(const juce::String& toneJsonString);
  // A tone block for `parsed`, not yet in a lane and not yet loading.
  std::unique_ptr<ChainBlock> makeToneBlock(const ParsedTone& parsed);
  // Point `block` at another tone in place; the caller queues the load.
  static void retoneBlock(ChainBlock& block, const ParsedTone& parsed);
  // Land a fresh tone block on the insert slot `targetInsertId` (stale or
  // absent: the active lane's first), handing the slot it took to
  // `displaced` when given. Caller holds chainMutex.
  ChainBlock& placeToneBlock(std::unique_ptr<ChainBlock> block, const std::string& targetInsertId,
                             std::unique_ptr<ChainBlock>* displaced = nullptr);

  // Undo/redo internals (ProcessorHistory.cpp).
  // Snapshot every lane, the routing and the stereo mode as a ValueTree. History snapshots stay
  // settings-only; presets embed the model bytes so they load offline.
  // Caller must hold chainMutex.
  juce::ValueTree captureChainSnapshot(bool includeModelData = false) const;
  // Record the pre-mutation state before a chain edit. `coalesceKey` groups a
  // continuous gesture (knob/EQ drags) into a single undo step; pass an empty
  // string for discrete edits. Caller must hold chainMutex.
  void pushChainHistory(const juce::String& coalesceKey = {});
  // Restore a snapshot by reconciling against the live chains: blocks whose
  // tone/model still match keep their loaded engines (undoing a knob tweak
  // never reloads a model); everything else is rebuilt and queued for a
  // background load. Caller must hold chainMutex, and must destroy the
  // returned retired blocks *after* releasing it (engine teardown is heavy).
  [[nodiscard]] Lane restoreChainSnapshot(const juce::ValueTree& snapshot);
  // One lane of a restore. `live` holds the rig's blocks by id, from every
  // lane, so a block the snapshot has in another lane moves there with its
  // engine; each block the lane takes leaves the pool.
  using BlockPool = std::map<std::string, std::unique_ptr<ChainBlock>>;
  void reconcileChainFromTree(const juce::ValueTree& chainState, Lane& target, BlockPool& live);
  // Queue a background download+prepare of `block`'s active model, resolving
  // url/name from its tone JSON. Used by undo/redo when a restored block's
  // model isn't cached in memory anymore. When the model can't even be
  // resolved from the stored tone JSON (corrupt/legacy state), the block is
  // flagged loadFailed so the UI shows the retry affordance instead of an
  // eternal loader.
  void queueActiveModelLoad(ChainBlock& block);

  ChainHistory chainHistory;
  // Flips exchange undo and redo with the other rig. Only chain edits,
  // including real preset loads, add entries to the live history.
  ChainHistory parkedChainHistory;

  // Block clipboard (see copyChainBlock/pasteChainBlock). `settings` is a
  // serializeBlockSettings tree (invalid = nothing copied); the model bytes
  // ride separately so paste comes up without a network round trip, exactly
  // like duplicate. Guarded by chainMutex; in-memory only (deliberately not
  // part of the DAW session state).
  juce::ValueTree blockClipboardSettings;
  std::map<int, std::vector<uint8_t>> blockClipboardModelCache;

  // MIDI performance handlers (wired to midiMapper in the constructor,
  // both invoked on the message thread).
  // Program change n loads the nth preset in list order (user first, then
  // factory; the same order the preset browser shows and numbers).
  // Out-of-range programs are ignored.
  bool loadPresetAtIndex(int index);
  // Step the active preset through the list order, wrapping at the ends:
  // the MIDI twin of the preset bar's ‹ › buttons (mapped "presetPrevious" /
  // "presetNext" controls land here). With no active preset, a forward step
  // starts at the first preset and a backward step at the last.
  bool stepPreset(int delta);
  // Toggle the enabled flag of a lane's Nth tone block (0-based, insert
  // slots skipped). Positional so mappings survive tone swaps and preset
  // loads. No-op when the lane is shorter than N, and for the Right lane
  // outside stereo mode, so an inert lane is never edited invisibly.
  bool toggleBlockPower(int position, bool rightLane);

  // Preset internals (ProcessorPresets.cpp).
  // The faceplate parameters a preset carries. Explicitly scoped: rig
  // calibration (calibrateInput, inputCalibrationLevel) and the global
  // loudness target (targetLoudness) describe the user's setup, not the
  // tone, so they stay out of presets. (Per-block normalization rides the
  // chain snapshot itself.)
  static const std::vector<juce::String>& presetParameterIds();
  void setActivePreset(const juce::String& id, const juce::String& name);
  // True when nothing distinguishes the state from a fresh instance: no
  // active preset, mono mode, no tone blocks, every preset-managed parameter
  // at its default. Ships as getChainState's `atDefault`, which greys the
  // top bar's New button. Caller must hold chainMutex.
  bool isChainAtDefault() const;

  PresetManager presetManager;
  // Shown in the preset pill; guarded by chainMutex (written on the message
  // thread, read by getChainState).
  juce::String activePresetId;
  juce::String activePresetName;

  // Host program API internals (ProcessorPresets.cpp). The count is a hard
  // constant: JUCE's VST3 wrapper sizes its program parameter once at
  // construction, and a count that tracked the user-editable preset list
  // would leave hosts stale (or kill the mechanism outright below two
  // presets). 128 covers the MIDI program range; slots past the list end
  // are inert.
  static constexpr int kNumHostPrograms = 128;
  // Message-thread work for a setCurrentProgram call from another thread
  // (-1 = none, last one wins); drained in handleAsyncUpdate.
  std::atomic<int> pendingHostProgram{-1};
  // Load the program's preset (message thread). Empty slots are ignored;
  // re-selecting the already-active preset is a no-op (hosts echo the
  // program parameter back after every change and on session restore, and a
  // reload would wipe knob tweaks made since the preset loaded).
  void applyHostProgram(int index);
  // Short-lived preset-list snapshot for getProgramName: hosts ask for all
  // 128 names in a row and list() rescans the preset folders on every call,
  // so names must not cost a folder scan each. Message thread only; preset
  // mutations clear it so fresh names show immediately.
  std::vector<PresetManager::Info> hostProgramInfoCache;
  juce::uint32 hostProgramInfoCacheTime{0};

  // True when running as the standalone app with a mono input device selected.
  // Detected in prepareToPlay (device changes re-trigger it); processBlock then
  // duplicates channel 0 into channel 1 so the dry path is heard on both
  // speakers. Without this, a mono interface/mic only ever feeds the left
  // channel and an empty (or IR-only) chain plays back one-sided.
  std::atomic<bool> standaloneMonoInput{false};

  // Output-side twin: the standalone app with a one-channel output device.
  // The buffer can still be stereo then (the device only plays channel 0),
  // so this feeds stereoOutputDetected below; without it Spread would run
  // and the listener would hear half the double, and a stereo-chain rig
  // would play its Left chain alone instead of the mono sum.
  std::atomic<bool> standaloneMonoOutput{false};

  // The lanes, indexed by ChainSide (see ChainBlock.h). Kept as one array so
  // per-lane logic (find, meters, serialization, reconciliation) is written
  // once.
  std::array<Lane, kNumLanes> lanes;
  Lane& lane(ChainSide side) { return lanes[static_cast<size_t>(laneIndex(side))]; }
  const Lane& lane(ChainSide side) const { return lanes[static_cast<size_t>(laneIndex(side))]; }

  std::atomic<bool> stereoEnabled{false};
  // Which lane loadTone inserts into when the target insert id is stale.
  // Set by the UI when an Add starts; not a view mode.
  ChainSide pendingAddSide{ChainSide::Left};
  juce::CriticalSection chainMutex;

  // Routing state (see the public setChainBranch / setChainMerge), guarded
  // by chainMutex. A shared lane is live while `active`; `home` is the
  // chain its blocks were taken from and return to when the routing is
  // cleared. Invariant: not active ⇒ that shared lane is empty.
  //
  // processChainStage is one fixed sequence over the lanes, where every
  // topology is the same sequence with empty segments:
  //   head    lane(Head), then (stereo mode) copied to both chains
  //   chains  lane(Left) ∥ lane(Right) in stereo mode, lane(Left) in mono
  //   merge   (stereo mode) both chains mixed onto one bus (MergeMixer)
  //   tail    lane(Tail) on the bus, like a mono chain
  struct SharedLane {
    bool active{false};
    ChainSide home{ChainSide::Left};
  };
  SharedLane chainBranch;  // lane(Head)
  SharedLane chainMerge;   // lane(Tail)
  // The chains run through the MergeMixer: merged, in stereo mode.
  bool mergeMixing() const { return chainMerge.active && stereoEnabled.load(); }
  // The gestures behind the public calls: `laneSide` is the shared lane
  // (Head for a branch, Tail for a merge), `shared` its routing state.
  bool setSharedLane(SharedLane& shared, ChainSide laneSide, const juce::String& side,
                     const std::string& afterBlockId);
  bool clearSharedLane(SharedLane& shared, ChainSide laneSide);
  // A branched stereo rig has a single (mono) source: the head runs on one
  // signal, and a stereo feed would silently drop a channel.
  bool branchNeedsMonoInput() const { return chainBranch.active && stereoEnabled.load(); }
  // Put the input mode on a definite channel when the rig needs one.
  // (Presets don't carry the input mode, and mono mode takes any feed, so
  // every way into a branched stereo rig calls this.)
  void enforceBranchInputMode() {
    if (branchNeedsMonoInput() && isStereoFeed(getInputMode()))
      inputMode.store(static_cast<int>(InputMode::Left));
  }

  // NAM level context, shared by the audio loop and getChainState. Call
  // with chainMutex held.
  // The index of the lane's last loaded, enabled NAM, or -1.
  static int lastNamIndex(const Lane& l);
  static bool laneHasNam(const Lane& l) { return lastNamIndex(l) >= 0; }
  // A loaded, enabled NAM runs downstream of `side` in a later lane: the
  // head is followed by the chains and the tail, each chain by the tail.
  bool namFollows(ChainSide side) const;
  // The index NAMs of `side` have to be ahead of to be mid-chain: past the
  // lane's end when a NAM follows it.
  int midChainLimit(ChainSide side) const {
    return namFollows(side) ? static_cast<int>(lane(side).size()) : lastNamIndex(lane(side));
  }
  // The merge bus is mono: a loaded, enabled NAM sits in the tail.
  bool mergeTailHasNam() const { return laneHasNam(lane(ChainSide::Tail)); }

  // The merge point's DSP, at the chain rate. `mergeMixerSnapPending` makes
  // the audio thread jump the mixer straight to the live parameters on its
  // next merged callback instead of gliding there: raised by every callback
  // that does not run the mixer and whenever it is re-prepared, so the
  // mixer starts from the parameters each time it comes into use (which
  // always happens under silence). Guarded by chainMutex.
  MergeMixer mergeMixer;
  bool mergeMixerSnapPending{true};
  MergeMixerParams mergeMixerParams(bool stereoBus) const;
  // Size everything that lives in the chain domain for its current rate and
  // block size. Caller holds chainMutex.
  void prepareChainDomainBuffers();

  // Auto-align on a merged rig. The probe measures the two chains against
  // each other, but a merged rig's chains never reach the chain output.
  // So while the probe owns the chain input (`rtMergeProbeBypass`, resolved
  // per callback from AutoOffset::renderProbeInput; the output is fully
  // muted for exactly that window) the chain stage leaves the two chain
  // signals on the output channels unsummed, where the image stage's
  // capture tap reads them exactly as it reads two unmerged chains: same
  // rate, same boundary path, no second code path in AutoOffset. The tail
  // meanwhile runs on silence in `mergeProbeTailScratch` (chain domain,
  // output discarded), so a reverb in it rings out under the mute instead
  // of swallowing the sweep and playing it back after the unmute.
  bool rtMergeProbeBypass = false;
  juce::AudioBuffer<float> mergeProbeTailScratch;

  // Global chain-edit fade (see ChainEditFade / requestChainEditFadeAndWait).
  // The gain rides the host-rate buffer right after the chain stage; the
  // smoother is audio-thread-only, the flags are the cross-thread handshake.
  std::atomic<bool> chainEditFadePending{false};
  std::atomic<bool> chainEditFadeDone{false};
  juce::LinearSmoothedValue<float> chainEditFadeGain;
  // Deferred-release bookkeeping (releaseChainEditFadeWhenLoadsSettle): the
  // generation stamps which fade session a background waiter belongs to
  // (a newer ChainEditFade invalidates in-flight waiters), and the deadline
  // caps how long a restore may hold the chain muted while models load.
  std::atomic<int> chainEditFadeHoldGeneration{0};
  std::atomic<juce::uint32> chainEditFadeHoldDeadlineMs{0};
  // Ramp length of the current fade session (see ChainEditFade). The audio
  // thread reads it whenever the fade changes direction.
  std::atomic<float> chainEditFadeSeconds{static_cast<float>(kWetFadeSeconds)};
  // When the current fade session asked for the mute, and how long the last
  // whole-chain restore kept the output muted (see getLastChainEditMute).
  std::atomic<juce::uint32> chainEditFadeStartMs{0};
  std::atomic<int> lastChainEditMuteMs{-1};
  std::atomic<bool> lastChainEditMuteWaitedOnLoads{false};

  // ##########
  // Gapless preset switching (see loadPreset in ProcessorPresets.cpp).
  //
  // A preset switch is staged: every engine the new chain needs is built
  // while the current rig keeps playing, then the restore splices the ready
  // engines in under one switch-ramp mute. The build runs on a single
  // low-priority thread, so a switch costs at most one core beside the
  // audio threads on any target.
  // ##########

  // One engine of a staged switch, keyed by the snapshot block it is for:
  // the identity it was built against, the bytes to build from, and the
  // result once built.
  struct StagedEngine {
    ChainBlockType type = ChainBlockType::NAM;
    int toneId = 0;
    int modelId = 0;
    double slimSize = 0.0;
    std::vector<uint8_t> bytes;
    PreparedBlockModel prepared;
  };
  struct StagedPreset {
    int generation = 0;
    juce::String presetId;
    juce::ValueTree preset;
    // The compare slot this switch brings in (see toggleCompareSlot); -1
    // for a preset load.
    int compareSlot = -1;
    std::map<std::string, StagedEngine> engines;  // by snapshot block id
    juce::uint32 requestedAtMs = 0;
    int buildMs = 0;
  };

  /** The engines `snapshot`'s restore will need and can be built ahead from
      bytes in hand (embedded in the preset, or cached on the live block),
      following reconcileChainFromTree's reuse rule. Blocks whose bytes need
      a network fetch are left to the restore, which loads them under the
      mute. Call with chainMutex held. */
  std::map<std::string, StagedEngine> planStagedEngines(const juce::ValueTree& snapshot) const;
  /** Stage job: build every planned engine, then hand the preset to the
      message thread (handleAsyncUpdate) for the splice. */
  void buildStagedPreset(const std::shared_ptr<StagedPreset>& staged);
  /** A preset's tree for the rig as it stands: the chain snapshot with its
      model bytes and the preset-managed parameters. What savePreset writes
      and what a compare slot holds. */
  juce::ValueTree capturePresetTree() const;
  /** Switch to the rig in `preset` (a tree of capturePresetTree's shape),
      staged whenever the current rig is playing; the body of loadPreset.
      `compareSlot` names the compare slot the tree is (-1: a preset). */
  bool switchToPreset(const juce::String& presetId, const juce::ValueTree& preset,
                      int compareSlot = -1);
  /** The splice: mute over the switch ramp, restore the chain (installing
      `staged`'s engines where it has them), set the faceplate parameters,
      release. Message thread. `compareSlot` stands in for `staged`'s when
      the switch was not staged. */
  void applyPreset(const juce::String& presetId, const juce::ValueTree& preset,
                   StagedPreset* staged = nullptr, int compareSlot = -1);
  /** Restore hook (reconcileChainFromTree): install the engine staged for
      `block`. False when none fits, and the block loads in the background. */
  bool installStagedEngine(ChainBlock& block);
  /** Set every preset-managed parameter from `params` (a preset's Params
      tree); ids it doesn't carry land on their defaults. */
  void applyPresetParameters(juce::ValueTree params);
  /** A new owner takes the chain (a newer switch, undo/redo, project
      restore, reset): any switch still staging stands down. Returns the
      generation the caller now holds. */
  int supersedeStagedPreset();

  // Stamps each switch; a staged build carrying an older value stands down.
  std::atomic<int> presetStageGeneration{0};
  // The preset a staged switch is heading for, empty when none is in
  // flight. Guarded by chainMutex, like activePresetId.
  juce::String pendingPresetId;
  // The preset the next relative step or program echo should measure from:
  // the one being switched to, else the active one. Call with chainMutex held.
  const juce::String& targetPresetId() const {
    return pendingPresetId.isNotEmpty() ? pendingPresetId : activePresetId;
  }
  // A finished build waiting for the message thread.
  juce::CriticalSection stagedPresetLock;
  std::shared_ptr<StagedPreset> readyStagedPreset;
  // The engines the restore in progress may install; set by applyPreset for
  // the span of its restore, under chainMutex.
  std::map<std::string, StagedEngine>* stagedEngines = nullptr;

  // A/B compare (see the public toggleCompareSlot). A slot holds a rig as a
  // preset tree (the shape capturePresetTree writes, minus folder artwork)
  // and the preset it was showing; an invalid tree is a slot not stored
  // yet. `settings` and `params` are the same rig without its model bytes:
  // what the live rig is checked against, so a rig that was not touched
  // since it was stored or brought in is not captured again.
  // `compareLive` is the slot the live rig belongs to, `comparePending` the
  // one a staged switch is bringing in (-1: none), which any newer owner of
  // the chain stands down (supersedeStagedPreset). Guarded by chainMutex.
  struct CompareSlot {
    juce::ValueTree preset;
    juce::ValueTree settings;
    std::vector<float> params;
    juce::String presetId;
  };
  std::array<CompareSlot, 2> compareSlots;
  // One input choice for both rigs. A branch can temporarily force Left
  // without changing the player's choice for the unbranched rig.
  InputMode compareInput = InputMode::Stereo;
  int compareLive = 0;
  int comparePending = -1;
  // The slot the UI shows: where the rig is heading. Call with chainMutex held.
  int compareSlotShown() const { return comparePending >= 0 ? comparePending : compareLive; }
  // The live rig as a slot. Takes chainMutex itself, for the settings
  // snapshot an undo step takes and one copy of each model's bytes, and
  // nothing else: the trees those bytes go into are built after it is
  // released, and no artwork file is read (the session keeps its stash
  // copy; a slot is never saved).
  CompareSlot captureCompareSlot() const;
  // Whether the live rig is still what `slot` holds. Takes chainMutex for
  // the settings snapshot alone.
  bool compareSlotIsCurrent(const CompareSlot& slot) const;
  // The preset-managed parameters, normalised.
  std::vector<float> presetParameterValues() const;
  // A preset's Params tree for the parameters as they stand.
  juce::ValueTree capturePresetParams() const;

  // Milliseconds timestamp of the last processBlock, for isAudioActive().
  std::atomic<juce::int64> lastAudioCallbackMs{0};

  // Output-stage gain (main level only; the balance trim lives in the
  // post-chain image matrix, pre-pan), smoothed so knob moves glide instead
  // of stepping once per block. Audio thread only.
  juce::SmoothedValue<float> outputGainSmoother;

  // Tuner mute: UI-set flag, faded through outputGainSmoother in the output
  // stage. Only honoured while the tuner is enabled (setTunerEnabled(false)
  // clears it).
  std::atomic<bool> tunerMuted{false};
  bool tunerMuteActive() const { return tunerMuted.load() && tuner.isEnabled(); }

  // Monotonic revision of everything getChainState() reports. Bumped on every
  // chain mutation (structure, params, load completion, stereo/side changes)
  // so the UI can cheaply skip resyncs when nothing changed. Mutable + const:
  // getChainState() promotes settled gesture edits into a bump (see below).
  mutable std::atomic<juce::uint32> chainRevision{1};
  void bumpChainRevision() const { chainRevision.fetch_add(1); }

  // Deferred revision bump for continuous gestures (knob/EQ drags). Bumping
  // per drag tick would make every 500 ms poll re-serialize and re-ship the
  // whole chain mid-gesture; instead the mutator records "params changed at
  // <now>" and getChainState() converts it into a real bump once the gesture
  // has been quiet for kGestureSettleMs. The dragging view holds its own
  // optimistic value, so nothing is stale meanwhile.
  static constexpr juce::int64 kGestureSettleMs = 400;
  mutable std::atomic<juce::int64> pendingParamBumpAt{0};  // 0 = nothing pending
  void deferredRevisionBump() { pendingParamBumpAt.store(juce::Time::currentTimeMillis()); }

  // Queue a background download+prepare of a tone's model for `blockId`.
  // Shared by loadTone (new block) and swapTone (existing block).
  void queueToneLoad(const std::string& blockId, int modelId, const juce::String& modelUrl,
                     const juce::String& modelName, ChainBlockType type);

  // Flip a block's loadFailed flag (with a revision bump) after a background
  // download/prepare failure, so the UI can offer a retry instead of showing
  // loading dots forever. No-op if the block is gone.
  void markBlockLoadFailed(const std::string& blockId);

  // Chain-domain resampling boundary (see ChainDomain.h).
  // Engaged (non-null) only when the host rate differs from the chain base
  // rate; created/reset in prepareToPlay, so the audio thread never sees it
  // change.
  std::unique_ptr<ChainBoundaryResampler> chainBoundary;
  // Chain oversampler (see ChainOversampler.h).
  // Raises the chain rate to kChainBaseSampleRate × factor inside the
  // boundary. Factor 1 = transparent passthrough. The factor atomic is the
  // single source of truth for the live chain rate; it's only written inside
  // the re-prepare paths (prepareToPlay / applyOversamplingSettings) while
  // the chain is quiesced.
  ChainOversampler chainOversampler;
  std::atomic<int> chainOversampleFactor{1};
  // The chain stage behind the oversampler: the callable both invocation
  // paths (direct and boundary) share.
  void processOversampledChainStage(float** inputs, float** outputs, int numFrames);
  // The encapsulated callback, built once in the constructor (capturing only
  // `this`) so processBlock never allocates a std::function per audio block.
  ChainBoundaryResampler::BlockProcessFunc chainStageFunc;
  // Boundary latency in host samples (0 at a 48k host). Constant per host
  // rate; chain edits never change reported latency.
  int chainBoundaryLatency = 0;
  // Reports boundary + pitch shift latency to the host. Message thread:
  // prepareToPlay, and the pitch power / window parameter changes (the
  // only runtime latency edges).
  void updateLatency();
  // Second channel handed to the boundary when the host buffer is mono (the
  // boundary is a fixed 2-channel container). Silent in mono chain mode;
  // with stereo chains it becomes the Right lane's working channel: fed a
  // copy of the mono input per slice, and folded into channel 0 by the
  // image stage afterwards.
  juce::AudioBuffer<float> chainScratchChannel;
  // Per-callback routing state for processChainStage, set by processBlock
  // under chainMutex just before invoking the stage (audio thread only).
  // rtStereoChains follows the *mode* alone: stereo chains run on any rig
  // (a mono rig hears them summed; see processImageStage).
  int rtChainChannels = 2;
  // The rig can reproduce stereo this callback (see processBlock); a merged
  // chain's bus is stereo only then.
  bool rtStereoRig = true;
  bool rtStereoChains = false;
  // Dual Mono input mode in effect for this callback: dualMonoEngaged() on
  // a stereo buffer, resolved once at the top of processBlock (before the
  // input fold, which keys on it). The lane's 2-channel buffer is two takes:
  // stereo IRs convolve their left channel on both sides (as inside a
  // stereo-mode lane) and Spread stays idle, the output already being two
  // real channels.
  bool rtDualMono = false;
  // Spread sits before the chain this callback: the placement is Pre on a
  // mono chain, on a rig that can reproduce the double, and Dual Mono is not
  // already supplying two takes.
  bool rtSpreadPre = false;
  // How the NAM engines run their voices this callback (see NamEngine.h):
  // Two under Dual Mono; under Spread Pre, whatever its second voice is
  // doing (preVoices); One otherwise.
  NamEngine::Voices rtNamVoices = NamEngine::Voices::One;
  // The chain's two channels carry two different signals this callback, one
  // per voice: Dual Mono, or Spread Pre powered with its second voice awake.
  // Balance trims the two voices against each other and the block analyzers
  // keep the channels apart.
  bool rtTwoVoices = false;

  // Spread Pre's second voice. It only earns its CPU while Spread is on, so
  // it sleeps otherwise, and a voice that sat out has to be warmed before it
  // is heard (NamEngine::Voices::Warming). Powering Spread on warms it and
  // only then fades the double in; powering off fades the double out, lets
  // the two voices converge on the now identical input, then sleeps it. No
  // mute, no rebuild. `preVoiceCountdown` (host samples) times both waits.
  // Audio thread, under chainMutex (resolvePreVoices).
  enum class PreVoices { Asleep, Warming, Awake };
  PreVoices preVoices = PreVoices::Asleep;
  int preVoiceCountdown = 0;
  void resolvePreVoices();
  void advancePreVoices(int numSamples);
  // Host samples a sleeping second voice needs before it matches the first:
  // the longest receptive field among the chain's two-voice engines, plus
  // slack for the chain boundary's buffering.
  int preVoiceWarmupSamples() const;
  // True when this callback's chain stage should fork the two chains across
  // cores (see RtWorkerPool.h): multi-core enabled, workers healthy, stereo
  // chains active, and both sides of the parallel section actually carry
  // work. Resolved once per processBlock under chainMutex.
  bool rtParallelLanes = false;
  // Per-callback pool handle for NAM phase forks (see NamEngine::process):
  // &rtWorkerPool when multi-core is enabled and workers are up, nullptr
  // otherwise (phases run serially). Unlike the lane fork this doesn't need
  // stereo mode; a mono chain's oversampled NAM blocks fork too. Resolved
  // once per processBlock under chainMutex.
  RtWorkerPool* rtPhasePool = nullptr;

  // Multi-core processing (see the public getMultiCoreEnabled).
  // One pool serves both parallel sections: the stereo lane fork and the
  // NAM phase forks nested inside a lane. The threads live from
  // prepareToPlay to releaseResources regardless of the setting (parked
  // threads are ~free); the setting only gates dispatch, so toggling it is
  // glitch-free and instant.
  RtWorkerPool rtWorkerPool;
  static bool readPersistedMultiCoreEnabled();
  std::atomic<bool> multiCoreEnabled{readPersistedMultiCoreEnabled()};
  // Hosts hand the device's os_workgroup here (AU/Standalone on macOS);
  // forward it so the workers get scheduled with the audio deadline.
  void audioWorkgroupContextChanged(const juce::AudioWorkgroup& workgroup) override {
    rtWorkerPool.setAudioWorkgroup(workgroup);
  }
  // Does the lane do any audible processing? Gates the fork: dispatching an
  // idle lane costs more than running its (empty) loop inline. A block
  // still gliding through its wet fade counts as work.
  static bool laneHasWork(const Lane& l) {
    for (const auto& block : l)
      if (block->type != ChainBlockType::INSERT && block->loaded)
        return true;
    return false;
  }

  // TONE3000 OAuth access token (Bearer) and its API origin. Read by
  // `fetchModelFromUrl` from any thread; written by the UI thread via
  // `setAccessToken`.
  juce::String accessToken;
  juce::String accessTokenOrigin;
  mutable juce::CriticalSection accessTokenMutex;
  
  // Thread pool for background model loading
  juce::ThreadPool loadingThreadPool;
  // Staged preset builds (see "Gapless preset switching" above).
  juce::ThreadPool presetStagePool;

  int maxBlockSize = 0;
  bool eqParamsDirty = true;
  // Tracks the tone stack's power switch across blocks so re-enabling can
  // reset the filters (stale biquad state would otherwise ring).
  bool toneEqWasEnabled = true;

  // Input-stage noise gate (post input gain, host rate). The power switch is
  // tracked across blocks so re-enabling resets the detector; a stale
  // envelope must never decide the first block after power-on.
  NoiseGate inputGate;
  bool gateWasEnabled = true;

  // Input-stage pitch shifter (post gate, host rate; see PitchShift.h). Runs
  // while powered and through its power-off blend, then not at all, so a
  // powered-off plugin stays bit-exact and zero-latency. The latency it
  // adds is reported from the message thread (see updateLatency), never
  // from processBlock.
  PitchShift pitchShift;

  // Raw APVTS parameter atomics, resolved once in the constructor. The audio
  // thread reads these every block; getRawParameterValue is a string-keyed
  // map lookup and has no business on the RT path.
  struct ParamRefs {
    std::atomic<float>* inputLevel = nullptr;
    std::atomic<float>* outputLevel = nullptr;
    std::atomic<float>* outputBalance = nullptr;
    std::atomic<float>* spreadEnabled = nullptr;
    std::atomic<float>* spreadOffset = nullptr;
    std::atomic<float>* spreadWobble = nullptr;
    std::atomic<float>* spreadWobbleEnabled = nullptr;
    std::atomic<float>* spreadCrossover = nullptr;
    std::atomic<float>* spreadCrossoverEnabled = nullptr;
    std::atomic<float>* spreadDiffuseEnabled = nullptr;
    std::atomic<float>* alignEnabled = nullptr;
    std::atomic<float>* alignOffset = nullptr;
    std::atomic<float>* alignWobble = nullptr;
    std::atomic<float>* alignWobbleEnabled = nullptr;
    std::atomic<float>* alignCrossover = nullptr;
    std::atomic<float>* alignCrossoverEnabled = nullptr;
    std::atomic<float>* alignDiffuseEnabled = nullptr;
    std::atomic<float>* chainPanLeft = nullptr;
    std::atomic<float>* chainPanRight = nullptr;
    std::atomic<float>* chainSoloLeft = nullptr;
    std::atomic<float>* chainSoloRight = nullptr;
    std::atomic<float>* chainInvertLeft = nullptr;
    std::atomic<float>* chainInvertRight = nullptr;
    std::atomic<float>* toneBass = nullptr;
    std::atomic<float>* toneMid = nullptr;
    std::atomic<float>* toneTreble = nullptr;
    std::atomic<float>* gateThreshold = nullptr;
    std::atomic<float>* gateEnabled = nullptr;
    std::atomic<float>* gateRelease = nullptr;
    std::atomic<float>* gateHold = nullptr;
    std::atomic<float>* gateRange = nullptr;
    std::atomic<float>* toneEqEnabled = nullptr;
    std::atomic<float>* targetLoudness = nullptr;
    std::atomic<float>* calibrateInput = nullptr;
    std::atomic<float>* inputCalibrationLevel = nullptr;
    std::atomic<float>* osEnabled = nullptr;
    std::atomic<float>* osFactor = nullptr;
    std::atomic<float>* pitchEnabled = nullptr;
    std::atomic<float>* pitchSemitones = nullptr;
    std::atomic<float>* pitchStep = nullptr;
    std::atomic<float>* pitchTonality = nullptr;
    std::atomic<float>* pitchWindow = nullptr;
    std::atomic<float>* pitchMix = nullptr;
    std::atomic<float>* matchEnabled = nullptr;
    std::atomic<float>* matchTrim = nullptr;
  } paramRefs;
  void resolveParamRefs();

  /** The oversampling factor the osEnabled/osFactor parameters currently
      request: 1 when disabled, else 2/4/8. */
  int resolvedOversampleFactor() const;

  // Oversampling live switching.
  // The osEnabled/osFactor listeners bounce to the message thread (relays
  // fire from UI/host threads), where applyOversamplingSettings re-rates the
  // whole chain domain under the chain-edit fade: linear engines re-prepare
  // in place, NAM engines rebuild off-thread from the model cache.
  void parameterChanged(const juce::String& parameterID, float newValue) override;
  void handleAsyncUpdate() override;
  void applyOversamplingSettings();

  // NAM engine voice count the current mode requires (see NamEngine.h):
  // two for a mono chain in Dual Mono or with Spread placed Pre, one
  // otherwise. Deliberately keyed on
  // the mode alone, not the rig: a rig change always comes through
  // prepareToPlay, which re-prepares (prewarms) every engine, so a voice
  // that idled on a mono rig never resumes with stale history. The loader
  // builds this many voices; the apply path and the helper below enforce it.
  int wantedNamVoices() const noexcept {
    return !stereoEnabled.load(std::memory_order_relaxed) &&
                   (getInputMode() == InputMode::DualMono || isSpreadPre())
               ? 2
               : 1;
  }
  // Rebuild (from the in-memory model cache, off-thread) every loaded NAM
  // engine whose voice count differs from wantedNamVoices(). Voices are
  // fixed at build like the phase count, and an idle voice would resume
  // with stale model history, so a mode change that moves the requirement
  // rebuilds rather than toggling a dormant voice. Marks the blocks
  // loading (`loaded` = false) exactly like applyOversamplingSettings, so
  // callers hold a ChainEditFade and release it when the loads settle.
  // Returns whether anything was queued. Caller holds chainMutex.
  bool requeueNamEnginesForVoiceCount();
  // A change that moves wantedNamVoices(): arms the chain-edit fade, runs
  // `change` under chainMutex (returning false abandons it, with nothing
  // rebuilt), rebuilds the engines for the new requirement and holds the
  // mute until they land, like a preset load. A chain with no NAM blocks
  // has nothing to wait for and the fade releases straight away. Message
  // thread. Returns what `change` returned.
  bool changeVoiceRequirement(const std::function<bool()>& change);
  // Shared tail of the two above: queue a cache-first rebuild of `block`'s
  // engine, marking it loading. Caller holds chainMutex.
  void requeueLoadedNamEngine(ChainBlock& block);

  // Per-block cached values (refreshed once per processBlock from paramRefs).
  float cacheInputLevel = 0.5f;
  float cacheOutputLevel = 0.5f;
  float cacheOutputBalance = 0.5f;
  bool cacheSpreadEnabled = false;
  float cacheSpreadOffset = 0.8125f;  // bipolar, 0.5 = center = 0 ms; default +15 ms R
  float cacheSpreadWobble = 0.25f;    // 0..1 of the ±1.2 ms wobble range
  bool cacheSpreadWobbleEnabled = true;
  float cacheSpreadCrossover = 0.5f;  // log map 32.5..520 Hz; 0.5 = 130 Hz
  bool cacheSpreadCrossoverEnabled = true;
  bool cacheSpreadDiffuseEnabled = true;
  bool cacheAlignEnabled = false;
  float cacheAlignOffset = 0.5f;   // bipolar, 0.5 = center = 0 ms
  float cacheAlignWobble = 0.25f;  // same span as spread's wobble
  bool cacheAlignWobbleEnabled = false;
  float cacheAlignCrossover = 0.5f;  // log map 32.5..520 Hz; 0.5 = 130 Hz
  bool cacheAlignCrossoverEnabled = false;
  bool cacheAlignDiffuseEnabled = false;
  float cacheChainPanLeft = 0.0f;
  float cacheChainPanRight = 1.0f;
  bool cacheChainSoloLeft = false;
  bool cacheChainSoloRight = false;
  bool cacheChainInvertLeft = false;
  bool cacheChainInvertRight = false;
  float cacheBassTone = 5.0f;
  float cacheMidTone = 5.0f;
  float cacheTrebleTone = 5.0f;
  float cacheGateThreshold = -80.0f;
  bool cacheGateEnabled = true;
  float cacheGateRelease = 50.0f;   // ms
  float cacheGateHold = 20.0f;      // ms
  float cacheGateRange = 80.0f;     // dB of attenuation when closed
  bool cacheToneEqEnabled = true;
  float cacheTargetLoudness = -18.0f;
  bool cacheCalibrateInput = false;
  float cacheInputCalibrationLevel = 12.0f;
  bool cachePitchEnabled = false;
  PitchShift::Params cachePitch;
  bool cacheMatchEnabled = false;
  float cacheMatchTrim = 0.0f;  // dB
  // The two as the linear gain the output stage multiplies in (unity while
  // off); recomputed when either moves.
  float cacheMatchGain = 1.0f;

  void updateEqCoefficients();
  void updateCachedParameters();
  void processToneStack(juce::AudioBuffer<float>& buffer);

  // DC blocker; ProcessorDuplicator runs one filter instance per channel, so a
  // single duplicator handles mono and stereo buffers alike.
  juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>
      dcBlocker;

  juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>
      bassFilter;
  juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>
      midFilter;
  juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>
      trebleFilter;

  // Per-lane dry-copy scratch for the block mix stage (chain-domain sized;
  // see chainDomainBlockSize). One buffer per lane so the stereo lanes own
  // disjoint scratch and can process concurrently; each stays 2-channel
  // because a lane can carry a stereo buffer (mono mode, the tail's bus).
  std::array<juce::AudioBuffer<float>, kNumLanes> laneDryScratch;
  double hostSampleRate = 48000.0;  // Default, updated dynamically in prepareToPlay

  // Default NAM A2 size for new blocks (see setNamSlimSizeDefault). Atomic:
  // written on the message thread, read wherever loadTone stamps a block.
  static double readPersistedNamSlimSizeDefault();
  std::atomic<double> namSlimSizeDefault{readPersistedNamSlimSizeDefault()};

  // Constructor step: applyMachineDefaultParameters over the settings file,
  // unless disabled for tests (see disableMachineDefaultParametersForTesting).
  void seedMachineDefaultParameters();

  // Audio-callback load (timed around processBlock); ships to the UI as the
  // `cpu` field of getMeterLevels for the hint-bar readout.
  juce::AudioProcessLoadMeasurer loadMeasurer;

  // Meter level tracking, per channel (mono sources report L == R).
  mutable std::atomic<float> inputMeterLevelL{-60.0f};
  mutable std::atomic<float> inputMeterLevelR{-60.0f};
  mutable std::atomic<float> outputMeterLevelL{-60.0f};
  mutable std::atomic<float> outputMeterLevelR{-60.0f};

  // True when the plugin is being fed a real stereo source (stereo bus in a
  // host, or a stereo input device in the standalone app). A capability flag:
  // the input-mode selection doesn't affect it. Drives the UI's input-mode
  // button and dual input meters. Reported via getChainState; see
  // updateStereoIoDetection().
  std::atomic<bool> stereoInputDetected{false};

  // True when the plugin can drive two distinct output channels (stereo bus
  // in a host, 2+ output channels in the standalone app). When false, Spread
  // stays idle no matter what its parameter says (the UI greys it out), and
  // stereo chains keep running but are summed to mono by the image stage
  // (see processImageStage; the UI shows a MONO chip on the pan rail).
  // Starts true so an editor opening before the first prepareToPlay doesn't
  // flash those states. Reported via getChainState; see
  // updateStereoIoDetection().
  std::atomic<bool> stereoOutputDetected{true};

  // Input channel mode (see InputMode). Atomic: written by the message
  // thread (faceplate button / state restore), read by the audio thread.
  std::atomic<int> inputMode{static_cast<int>(InputMode::Stereo)};
  bool isStandalone() const { return wrapperType == wrapperType_Standalone; }
  void updateStereoIoDetection();

  // Tuner pitch detection (fed from processBlock when enabled)
  TunerDetector tuner;

  // Auto balance measurement state.
  // Lock-free audio↔message thread handshake. The audio thread only touches
  // the accumulators while `autoBalanceState == Listening`; the message
  // thread only reads them after flipping the state to Measured, so the two
  // sides never race on the same phase.
  enum class AutoBalanceState : int { Idle = 0, Listening, Measured, TimedOut };
  std::atomic<int> autoBalanceState{static_cast<int>(AutoBalanceState::Idle)};
  // Sum of squares per channel. Written by the audio thread only; plain
  // doubles are safe because the message thread reads them strictly after
  // observing state == Measured (the atomic state store/load provides the
  // release/acquire ordering). The sample counters are atomic because the UI
  // polls them for progress while the audio thread is still accumulating.
  double autoBalanceSumL = 0.0, autoBalanceSumR = 0.0;
  std::atomic<juce::int64> autoBalanceSamples{0};
  std::atomic<juce::int64> autoBalanceElapsed{0};  // wall samples since arm, for the timeout
  float autoBalanceMatchedDb = 0.0f;               // result, valid in Measured
  // The tap listens wherever the two chains are still separate: after the
  // chain stage at the host rate, or at the merge point at the chain rate
  // on a merged rig. The counters are in samples of the tap's rate, which
  // the audio thread publishes here for the poll's progress readout.
  std::atomic<double> autoBalanceTapRate{48000.0};
  void runAutoBalanceStage(const float* left, const float* right, int numSamples,
                           double tapRate);

  // Post-chain stereo image engines, one per chain mode (the modes are
  // exclusive; the inactive one is force-idled, and mode switches happen under
  // the chain-edit fade, so the hard stop is inaudible):
  //  - Mono mode: the Spread builds a stereo image from the single chain
  //    (an ADT-style double; see Spread.h). Its output correlation ships to
  //    the UI via getMeterLevels. Idle on rigs that can't reproduce stereo.
  //  - Stereo mode: Align time-aligns the two chains via StereoOffset (see
  //    StereoOffset.h). Runs on any rig; on a mono rig it shapes the chains
  //    right before they are summed (see processImageStage).
  Spread spread;
  std::atomic<bool> spreadPre{false};  // placement; see setSpreadPre
  // The cached Spread parameters, decoded (audio thread). Placed before
  // the chain, Spread drops its precedence trim (see SpreadParams).
  SpreadParams spreadParams() const noexcept {
    auto params =
        SpreadParams::fromNormalized(cacheSpreadOffset, cacheSpreadWobble, cacheSpreadCrossover,
                                     cacheSpreadWobbleEnabled, cacheSpreadCrossoverEnabled,
                                     cacheSpreadDiffuseEnabled);
    params.precedenceTrim = !rtSpreadPre;
    return params;
  }
  // Spread's mono-safety meter: L/R correlation of the chain output while
  // Spread runs, read after the chain so it reports what is heard. 1 while
  // Spread is idle. Audio thread writes, getMeterLevels reads.
  DeckCorrelation spreadCorrelation;
  bool spreadCorrelationLive = false;  // audio thread: followers hold a reading
  StereoOffset stereoOffset;

  // Auto-align probe engine (sweep schedule + capture + estimation all live
  // in AutoOffset; the processor injects the probe, taps the chain outputs,
  // applies the mute stage, and writes the result to the parameters; see
  // the public startAutoOffset/pollAutoOffset above).
  AutoOffset autoOffset;

  // Loudness match (see the public startMatchMeasure). The meter lives in
  // LoudnessMatch; the processor feeds it the raw input and the output as it
  // leaves, carries the trim on the output stage's own gain (see
  // processBlock), and turns a finished reading into the reference or the
  // trim on the message thread (pollMatchMeasure).
  LoudnessMatch loudnessMatch;
  // No reference is any value above the range a loudness can take.
  static constexpr double kNoMatchReference = 1000.0;
  static constexpr double kMatchReferenceMin = LoudnessMatch::kAbsoluteGateLufs;
  static constexpr double kMatchReferenceMax = 12.0;
  // A reference read back from a project or the settings file: a number in
  // that range, or text that is nothing but one. Anything else (an empty
  // value, "-18oops", a hand edit) is no reference, where a lenient parse
  // would have read 0 or -18 and matched every tone to it.
  static std::optional<double> matchReferenceFrom(const juce::var& stored);
  // Atomic: hosts may read the state off the message thread.
  std::atomic<double> matchReference{kNoMatchReference};
  // What the measurement in flight is for, and when it was armed (the poll
  // gives up on a window no audio callback is driving). Message thread.
  MatchMeasure matchMeasureKind = MatchMeasure::Reference;
  juce::uint32 matchMeasureStartMs = 0;
  // The rig a measurement was armed on: the chain revision and every
  // parameter's value. A reading is only worth applying to the rig it was
  // taken from, so pollMatchMeasure drops one whose rig has moved since
  // (a tone swapped, Output raised, a knob nudged). Message thread.
  juce::uint32 matchMeasureRevision = 0;
  std::vector<float> matchMeasureParams;
  std::vector<float> allParameterValues() const;
  bool matchMeasureDisturbed() const;

  // Post-chain image matrix gains (per-chain balance trim × constant-power
  // pan, or the mono fold; see imageMatrixGains in ImageGains.h), smoothed
  // so balance/pan moves don't zipper. LtoR = how much of the Left chain
  // lands in the Right output, etc. At the centered/hard-panned default the
  // matrix is the identity and the image stage skips the mix loop entirely;
  // the fold configuration is never the identity, so it always runs.
  juce::SmoothedValue<float> imageGainLtoL, imageGainLtoR, imageGainRtoL, imageGainRtoR;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TONE3000Processor)
};
