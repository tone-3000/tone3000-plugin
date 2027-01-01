#include "Processor.h"
#include "ImageGains.h"
#if !HEADLESS
#include "NativeEditor.h"
#endif
#include "AppData.h"
#include "StageProfiler.h"
#include "StandaloneStateAutosave.h"
#include <cmath>
#include <mutex>
#include <optional>
#include <random>
#include <cstring>
#include <tuple>

// StandalonePluginHolder: used to inspect the audio device's active channels
// so we can detect a mono input or output (see standaloneMonoInput /
// standaloneMonoOutput).
#if !HEADLESS && JucePlugin_Build_Standalone && ! JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

// ##############
// MAIN PROCESSOR
// ##############
TONE3000Processor::TONE3000Processor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, juce::Identifier("PARAMETERS"), createParameterLayout()),
      // Unity-gain seeds so the duplicators own valid coefficients from birth;
      // prepareToPlay applies the real voicing via updateEqCoefficients().
      bassFilter(juce::dsp::IIR::Coefficients<float>::makeLowShelf(48000, 150.0f, 0.707f, 1.0f)),
      midFilter(juce::dsp::IIR::Coefficients<float>::makePeakFilter(48000, 425.0f, 0.7f, 1.0f)),
      trebleFilter(juce::dsp::IIR::Coefficients<float>::makeHighShelf(48000, 1800.0f, 0.707f, 1.0f)),
      // 2 threads for background loading, +1 so a chain-edit-fade release
      // waiter (releaseChainEditFadeWhenLoadsSettle) never serializes the
      // very loads it is waiting on.
      loadingThreadPool(3),
      presetStagePool(juce::ThreadPoolOptions{}
                          .withThreadName("Preset Stage")
                          .withNumberOfThreads(1)
                          .withDesiredThreadPriority(juce::Thread::Priority::low)) {
  // Attach the file logger first thing: state restore (and the background
  // model loads it queues) runs before prepareToPlay, and its diagnostics
  // would vanish with no logger attached.
  if (!juce::Logger::getCurrentLogger()) {
    juce::Logger::setCurrentLogger(new juce::FileLogger(getLogFile(), "TONE3000 JUCE Log"));
  }

  // Heal the per-user app-data folder before anything writes to it: a
  // root-owned folder fails every settings save and drop-stash write while
  // reads keep working (github issue #76; see ensureWritableDir, which logs
  // whatever it does). Once per process, like the stash GC below. The
  // folder itself was resolved (and, on iOS, filled from an earlier build's
  // container) by the member initialisers above, before the logger existed;
  // say here what that did.
  static std::once_flag appDataHealFlag;
  std::call_once(appDataHealFlag, [] {
    if (const auto adopted = t3k::appdata::adoptionReport(); adopted.isNotEmpty())
      juce::Logger::writeToLog("[AppData] " + adopted);
    ensureWritableDir(getSettingsFile().getParentDirectory());
  });

  // One-line snapshot of everything read from the shared machine-wide
  // settings file at construction, plus the file's own path and whether its
  // folder can be written at all: the first things to check when a
  // "settings/login don't persist" or "can't store dropped files" report
  // comes in (wrong/unwritable path, or the file simply isn't there yet).
  juce::Logger::writeToLog(
      "[Processor] Settings file: " + getSettingsFile().getFullPathName() +
      " (exists=" + juce::String(getSettingsFile().existsAsFile() ? "yes" : "no") +
      ") | multiCore=" + juce::String(multiCoreEnabled.load() ? "on" : "off") +
      " | dataDir=" +
      (getSettingsFile().getParentDirectory().hasWriteAccess() ? "writable" : "NOT WRITABLE"));

  resolveParamRefs();

  // Seed the Settings-page parameters (calibration, oversampling) from the
  // machine-wide defaults before the oversampling listeners attach: the
  // chain isn't prepared yet, so there is nothing to re-rate, and
  // prepareToPlay reads the factor fresh. A host restore that follows
  // (setStateInformation) overrides whatever lands here.
  seedMachineDefaultParameters();

  // Age out unused drop-loaded model stash files and sweep IR temp files
  // leaked by older builds (both no-ops after the process's first instance).
  cleanLocalModelStash();
  cleanLeakedIrTempFiles();

  // Oversampling settings apply through a message-thread bounce (see
  // applyOversamplingSettings); the relays can fire from any thread.
  parameters.addParameterListener("osEnabled", this);
  parameters.addParameterListener("osFactor", this);

  // The preset-managed faceplate params feed getChainState's atDefault flag,
  // so their changes must reach pollers (see parameterChanged).
  for (const auto& paramId : presetParameterIds())
    parameters.addParameterListener(paramId, this);

  // MIDI performance events (delivered on the message thread, see
  // MidiMapper): program changes and prev/next steps walk the preset list,
  // mapped block-power and stereo stomps route through the normal undoable
  // chain edit paths.
  midiMapper.onProgramChange = [this](int program) { loadPresetAtIndex(program); };
  midiMapper.onPresetStep = [this](int delta) { stepPreset(delta); };
  midiMapper.onBlockPowerToggle = [this](int index, bool right) {
    toggleBlockPower(index, right);
  };
  midiMapper.onStereoToggle = [this] { setStereoMode(!isStereoMode()); };

  // Both chains start at their minimum slot layout (kMinLaneSlots
  // pass-through insert placeholders). The right chain stays invisible until
  // stereo mode is enabled, but seeding it now keeps the invariant
  // unconditional. The shared lanes hold nothing until a routing is set.
  for (const ChainSide side : {ChainSide::Left, ChainSide::Right})
    normalizeLaneInserts(lane(side));
  // Built once (capturing only `this`) so invoking the boundary on the audio
  // thread never constructs a std::function per block.
  chainStageFunc = [this](float** inputs, float** outputs, int numFrames) {
    processOversampledChainStage(inputs, outputs, numFrames);
  };

  // iOS and Android standalone only: nothing else on those platforms ever
  // saves the plugin state, so the signal chain would not survive a relaunch
  // (see StandaloneStateAutosave.h). A no-op everywhere else.
  StandaloneStateAutosave::install();

  DBG("TONE3000Processor constructed");
}

// One-time string-keyed lookups; everything after this reads the atomics.
void TONE3000Processor::resolveParamRefs() {
  auto get = [this](const char* id) { return parameters.getRawParameterValue(id); };
  paramRefs.inputLevel = get("inputLevel");
  paramRefs.outputLevel = get("outputLevel");
  paramRefs.outputBalance = get("outputBalance");
  paramRefs.spreadEnabled = get("spreadEnabled");
  paramRefs.spreadOffset = get("spreadOffset");
  paramRefs.spreadWobble = get("spreadWobble");
  paramRefs.spreadWobbleEnabled = get("spreadWobbleEnabled");
  paramRefs.spreadCrossover = get("spreadCrossover");
  paramRefs.spreadCrossoverEnabled = get("spreadCrossoverEnabled");
  paramRefs.spreadDiffuseEnabled = get("spreadDiffuseEnabled");
  paramRefs.alignEnabled = get("alignEnabled");
  paramRefs.alignOffset = get("alignOffset");
  paramRefs.alignWobble = get("alignWobble");
  paramRefs.alignWobbleEnabled = get("alignWobbleEnabled");
  paramRefs.alignCrossover = get("alignCrossover");
  paramRefs.alignCrossoverEnabled = get("alignCrossoverEnabled");
  paramRefs.alignDiffuseEnabled = get("alignDiffuseEnabled");
  paramRefs.chainPanLeft = get("chainPanLeft");
  paramRefs.chainPanRight = get("chainPanRight");
  paramRefs.chainSoloLeft = get("chainSoloLeft");
  paramRefs.chainSoloRight = get("chainSoloRight");
  paramRefs.chainInvertLeft = get("chainInvertLeft");
  paramRefs.chainInvertRight = get("chainInvertRight");
  paramRefs.toneBass = get("toneBass");
  paramRefs.toneMid = get("toneMid");
  paramRefs.toneTreble = get("toneTreble");
  paramRefs.gateThreshold = get("gateThreshold");
  paramRefs.gateEnabled = get("gateEnabled");
  paramRefs.gateRelease = get("gateRelease");
  paramRefs.gateHold = get("gateHold");
  paramRefs.gateRange = get("gateRange");
  paramRefs.toneEqEnabled = get("toneEqEnabled");
  paramRefs.targetLoudness = get("targetLoudness");
  paramRefs.calibrateInput = get("calibrateInput");
  paramRefs.inputCalibrationLevel = get("inputCalibrationLevel");
  paramRefs.osEnabled = get("osEnabled");
  paramRefs.osFactor = get("osFactor");
  paramRefs.pitchEnabled = get("pitchEnabled");
  paramRefs.pitchSemitones = get("pitchSemitones");
  paramRefs.pitchStep = get("pitchStep");
  paramRefs.pitchTonality = get("pitchTonality");
  paramRefs.pitchWindow = get("pitchWindow");
  paramRefs.pitchMix = get("pitchMix");
}

juce::AudioProcessorValueTreeState::ParameterLayout TONE3000Processor::createParameterLayout() {
  juce::AudioProcessorValueTreeState::ParameterLayout layout;
  // The second ParameterID argument is the AU version hint. AU (Logic /
  // GarageBand) keys parameter identity on it, so once released: never reuse
  // or renumber a hint, and give every new parameter a fresh one.

  // Normalized 0..1 knob params get an explicit 1e-4 interval. The
  // (min, max, default) AudioParameterFloat constructor silently bakes a
  // 0.01 interval into the range, and convertFrom0to1 snaps every UI-set
  // value to that grid: 0.48 dB steps on the ±24 dB knobs, which
  // mangle typed values (-4.0 lands on -3.8; GitHub issue #16). 1e-4
  // matches the UI's own text-entry/fine-drag rounding (the Knob widget rounds
  // to 4 decimals), so the snap never moves a value the UI can produce.
  const auto normParam = [](const char* id, int versionHint, float defaultValue) {
    return std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{id, versionHint}, id,
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.0001f), defaultValue);
  };

  // Host text for the log-mapped real-unit ranges below (gate release,
  // pitch tonality). A NormalisableRange with skew lambdas has no
  // interval, and JUCE's default stringFromValue then prints seven
  // decimals; a float near 20 kHz only carries about four, so
  // text -> value -> text drifts in the last digits and clap-validator's
  // param-conversions test fails. Whole units, like the UI's own readouts
  // (KnobScale.h), round-trip exactly. Parsing stays JUCE's default
  // (getFloatValue), so a typed "12.5" still lands on 12.5.
  const auto wholeUnitText = [](const char* label) {
    return juce::AudioParameterFloatAttributes()
        .withLabel(label)
        .withStringFromValueFunction([](float v, int) { return juce::String(juce::roundToInt(v)); });
  };

  layout.add(normParam("inputLevel", 1, 0.5f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"toneBass", 2}, "toneBass", 0.0f, 10.0f, 5.0f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"toneMid", 3}, "toneMid", 0.0f, 10.0f, 5.0f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"toneTreble", 4}, "toneTreble", 0.0f, 10.0f, 5.0f));
  layout.add(normParam("outputLevel", 5, 0.5f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gateThreshold", 6}, "gateThreshold", -100.0f, 0.0f, -80.0f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"targetLoudness", 7}, "targetLoudness", -60.0f, 0.0f, -18.0f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"calibrateInput", 8}, "calibrateInput", false));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"inputCalibrationLevel", 9}, "inputCalibrationLevel", -60.0f, 60.0f, 12.0f));

  // Faceplate power switches (gate + global 3-band tone stack).
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"gateEnabled", 10}, "gateEnabled", true));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"toneEqEnabled", 11}, "toneEqEnabled", true));

  // Balance trim: 0.5 = centered (no effect), otherwise an opposing ±12 dB
  // trim between the two chains, applied before the chain pan blend (see the
  // post-chain image stage in processBlock). Pre-pan placement is what makes
  // the knob mean "match chain A to chain B": a setting dialed in while
  // hard-panned stays correct at any pan position. In mono+spread it tilts
  // the dry/lag sides L/R. Only active in stereo mode or mono+spread; the UI
  // hides the knob otherwise.
  layout.add(normParam("outputBalance", 12, 0.5f));

  // Spread (mono chain mode; see Spread.h and plugin/docs/stereo-image.md).
  // Offset is bipolar: 0.5 = center = 0 ms; below center lags the left
  // channel, above center the right (0..24 ms). Wobble is the random-walk
  // delay modulation depth (0..±1.2 ms absolute). Stored normalized;
  // SpreadParams decodes. Defaults land a tight classic ADT (+15 ms R, 25%
  // wobble) so powering spread on is audible immediately.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"spreadEnabled", 13}, "spreadEnabled", false));
  layout.add(normParam("spreadOffset", 14, 0.8125f));
  // Spread advanced-panel deck. All switches default on: the deck is
  // spread's core sound, the panel just exposes its sections. The crossover
  // cutoff rides the shared log map (deckCrossoverHz: 32.5..520 Hz,
  // 0.5 = 130 Hz).
  layout.add(normParam("spreadWobble", 15, 0.25f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"spreadWobbleEnabled", 16}, "spreadWobbleEnabled", true));
  layout.add(normParam("spreadCrossover", 17, 0.5f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"spreadCrossoverEnabled", 18}, "spreadCrossoverEnabled", true));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"spreadDiffuseEnabled", 19}, "spreadDiffuseEnabled", true));

  // Align (stereo chain mode; see StereoOffset.h): corrective alignment
  // delay between the two chains, same bipolar encoding as the spread
  // offset. Defaults to center; a corrective tool has no useful nonzero
  // default. Off by default; the UI shows an advert pill until powered on.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"alignEnabled", 20}, "alignEnabled", false));
  layout.add(normParam("alignOffset", 21, 0.5f));
  // Align advanced-panel deck: the same sections and knob spans as the
  // spread deck, but every switch defaults OFF, so align stays purely
  // corrective until the deck is asked for.
  layout.add(normParam("alignWobble", 22, 0.25f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"alignWobbleEnabled", 23}, "alignWobbleEnabled", false));
  layout.add(normParam("alignCrossover", 24, 0.5f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"alignCrossoverEnabled", 25}, "alignCrossoverEnabled", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"alignDiffuseEnabled", 26}, "alignDiffuseEnabled", false));

  // Stereo-mode chain pans: constant-power positions for the Left/Right
  // chain outputs (0 = hard left, 1 = hard right). The UI constrains the
  // Left chain to [0, 0.5] and the Right chain to [0.5, 1]; the DSP takes
  // any absolute position and skips the mix entirely at the hard-panned
  // default. chainPanLinked is a UI behavior flag (mirrored knob moves),
  // persisted as a parameter so sessions and presets restore it.
  layout.add(normParam("chainPanLeft", 27, 0.0f));
  layout.add(normParam("chainPanRight", 28, 1.0f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"chainPanLinked", 29}, "chainPanLinked", true));

  // Per-chain solos (stereo chain mode): audition one chain by muting the
  // other inside the image matrix (see imageMatrixGains). Monitoring state,
  // not tone, so presets don't capture them.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"chainSoloLeft", 30}, "chainSoloLeft", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"chainSoloRight", 31}, "chainSoloRight", false));

  // Per-chain polarity flips (stereo chain mode): captures don't share a
  // polarity convention, so two chains fed one instrument can land 180° out
  // (hollow, comb-y, cancels on a mono sum). The flip negates that chain
  // inside the image matrix (see imageMatrixGains). Tone state, unlike the
  // solos, so presets capture it.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"chainInvertLeft", 32}, "chainInvertLeft", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"chainInvertRight", 33}, "chainInvertRight", false));

  // Oversampling (Advanced settings; see ChainOversampler.h). Deliberately
  // not automatable: a factor change rebuilds every NAM engine and
  // re-prepares the whole chain. Choice index i maps to factor 2^(i+1).
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"osEnabled", 34}, "osEnabled", false,
      juce::AudioParameterBoolAttributes().withAutomatable(false)));
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"osFactor", 35}, "osFactor", juce::StringArray{"2x", "4x", "8x"}, 0,
      juce::AudioParameterChoiceAttributes().withAutomatable(false)));

  // Gate advanced-panel deck (right-click the Gate group; see
  // NoiseGate::Params for what each does and why the defaults are what they
  // are). Stored in real units like the threshold, so hosts and preset
  // files read ms / dB. Release rides a log map: the tight end (5-30 ms) is
  // where the ear resolves differences, and a linear knob would spend most
  // of its travel above 200 ms.
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gateRelease", 36}, "gateRelease",
      juce::NormalisableRange<float>(
          5.0f, 500.0f,
          [](float start, float end, float norm) { return start * std::pow(end / start, norm); },
          [](float start, float end, float ms) {
            return std::log(ms / start) / std::log(end / start);
          }),
      50.0f, wholeUnitText("ms")));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gateHold", 37}, "gateHold", 0.0f, 200.0f, 20.0f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gateRange", 38}, "gateRange", 20.0f, 80.0f, 80.0f));

  // Pitch shift (faceplate, right of the Gate group; see PitchShift.h). Off
  // by default: powering it on is what adds latency, so a fresh chain stays
  // transparent. The shift is a continuous float: with STEP on (the
  // default) the processor rounds it to whole semitones on the way to the
  // engine and the knob detents, with STEP off the knob sweeps smoothly
  // like a whammy pedal (Shift-drag for fine control). Older builds stored
  // these as transpose*; LegacyParamIds.h renames them on load.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"pitchEnabled", 39}, "pitchEnabled", false));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"pitchSemitones", 40}, "pitchSemitones",
      static_cast<float>(-PitchShift::kSemitoneRange), static_cast<float>(PitchShift::kSemitoneRange), 0.0f));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"pitchStep", 41}, "pitchStep", true));
  // Pitch advanced-panel deck, in real units like the gate deck's. The
  // tonality limit rides a log map over the range where it does something
  // on a guitar; its top end (20 kHz) is "off", the default: a pure shift.
  // The window (the engine's delay buffer, 20 / 30 / 40 / 60 ms) is a
  // 4-way choice and not automatable because, like the oversampling
  // factor, changing it changes the reported latency.
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"pitchTonality", 42}, "pitchTonality",
      juce::NormalisableRange<float>(
          PitchShift::kTonalityMinHz, PitchShift::kTonalityOffHz,
          [](float start, float end, float norm) { return start * std::pow(end / start, norm); },
          [](float start, float end, float hz) {
            return std::log(hz / start) / std::log(end / start);
          }),
      PitchShift::kTonalityOffHz, wholeUnitText("Hz")));
  juce::StringArray windows;
  for (const int ms : PitchShift::kWindowMs) windows.add(juce::String(ms) + " ms");
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"pitchWindow", 43}, "pitchWindow", windows,
      static_cast<int>(PitchShift::kDefaultWindow),
      juce::AudioParameterChoiceAttributes().withAutomatable(false)));
  // Dry/wet Mix: the same linear blend as a block's Mix (0 = dry, 1 = the
  // pure shift, the default), so the dry signal can be mixed back in.
  layout.add(normParam("pitchMix", 44, 1.0f));

  return layout;
}

int TONE3000Processor::resolvedOversampleFactor() const {
  if (paramRefs.osEnabled == nullptr || paramRefs.osFactor == nullptr)
    return 1;
  if (paramRefs.osEnabled->load() < 0.5f)
    return 1;
  const int choiceIndex = static_cast<int>(std::lround(paramRefs.osFactor->load()));
  return 1 << (juce::jlimit(0, 2, choiceIndex) + 1);
}

void TONE3000Processor::parameterChanged(const juce::String& parameterID, float newValue) {
  juce::ignoreUnused(newValue);
  if (parameterID == "osEnabled" || parameterID == "osFactor") {
    // Defer to the message thread: this can fire from the UI relays or host
    // restore, and the apply is heavy.
    triggerAsyncUpdate();
    return;
  }
  if (parameterID == "pitchEnabled" || parameterID == "pitchWindow") {
    // The only runtime latency edges. Hosts want latency changes off the
    // audio thread (VST3 restarts the component), so they ride the same
    // deferral as the oversampling settings; updateLatency() there is
    // idempotent, so a spurious run costs nothing.
    triggerAsyncUpdate();
  }
  // A preset-managed faceplate param moved, so getChainState's atDefault may
  // have flipped. Deferred like block-param drags: a real bump per change
  // would re-ship the whole chain state at knob-drag/automation rates.
  deferredRevisionBump();
}

void TONE3000Processor::handleAsyncUpdate() {
  applyOversamplingSettings();
  updateLatency();

  // A host called setCurrentProgram off the message thread: apply the
  // deferred program change here (last one wins, like MidiMapper's PC path).
  if (const int program = pendingHostProgram.exchange(-1); program >= 0)
    applyHostProgram(program);

  // A staged preset switch finished building: splice it in, unless a newer
  // owner took the chain meanwhile (see supersedeStagedPreset).
  std::shared_ptr<StagedPreset> staged;
  {
    juce::ScopedLock lock(stagedPresetLock);
    staged = std::move(readyStagedPreset);
  }
  if (staged != nullptr && staged->generation == presetStageGeneration.load())
    applyPreset(staged->presetId, staged->preset, staged.get());
  // `staged` dies here, outside chainMutex, with the outgoing engines it
  // took over: engine teardown is too heavy to run under the lock.
}

// Message thread. Boundary plus a powered pitch shifter's window; read from
// the parameters, not the audio thread's engine, so a change is reported
// exactly once and the report doesn't depend on a callback having run.
void TONE3000Processor::updateLatency() {
  int latency = chainBoundaryLatency;
  if (paramRefs.pitchEnabled->load() >= 0.5f) {
    const auto window =
        PitchShift::windowFromIndex(static_cast<int>(std::lround(paramRefs.pitchWindow->load())));
    latency += PitchShift::latencySamples(window, hostSampleRate);
  }
  setLatencySamples(latency);  // no-op (no host notification) when unchanged
}

// Message thread. Re-rates the whole chain domain after an osEnabled/osFactor
// change: the oversampler and every linear engine (EQ/spectrum/smoothers,
// plus each IR block's base-rate island; the convolvers themselves stay at
// the base rate untouched) re-prepare in place under the chain-edit fade;
// NAM engines need a different phase count, so they drop to dry passthrough
// and rebuild off-thread from the block's in-memory model cache, fading back
// in as each lands.
void TONE3000Processor::applyOversamplingSettings() {
  const int newFactor = resolvedOversampleFactor();
  if (newFactor == chainOversampleFactor.load())
    return;

  juce::Logger::writeToLog("[Processor] Oversampling ×" +
                           juce::String(chainOversampleFactor.load()) + " -> ×" +
                           juce::String(newFactor) + " (chain rate " +
                           juce::String(kChainBaseSampleRate * newFactor) + " Hz)");

  // Glide the chain output to silence, splice the rate change in between
  // callbacks, glide back: the same fade structural chain edits use.
  ChainEditFade fade(*this);
  juce::ScopedLock lock(chainMutex);

  chainOversampleFactor.store(newFactor);
  chainOversampler.prepare(newFactor, juce::jmax(1, chainBaseBlockSize()));

  // The chain-domain buffers grow with the factor.
  prepareChainDomainBuffers();

  for (auto& l : lanes)
    prepareChain(l);

  // IR blocks need nothing here: their convolvers run at the base rate
  // behind per-block islands (re-prepared by prepareChain above), so neither
  // the kernel nor the tail report moves with the factor. In-flight NAM
  // loads are left alone: the apply path's factor-drift guard re-queues
  // them itself.
  for (auto& l : lanes)
    for (auto& block : l)
      if (block->type == ChainBlockType::NAM && block->loaded && !block->modelLoading)
        requeueLoadedNamEngine(*block);

  bumpChainRevision();
}

void TONE3000Processor::requeueLoadedNamEngine(ChainBlock& block) {
  block.loaded = false;
  block.modelLoading = true;
  queueActiveModelLoad(block);
}

bool TONE3000Processor::requeueNamEnginesForVoiceCount() {
  const int wanted = wantedNamVoices();
  bool queued = false;
  for (auto& l : lanes) {
    for (auto& block : l) {
      // In-flight loads are left alone: the apply path's voice-drift guard
      // re-queues them itself (see applyPreparedModelToChainBlock).
      if (block->type != ChainBlockType::NAM || !block->loaded || block->modelLoading ||
          block->namEngine == nullptr || block->namEngine->getVoiceCount() == wanted)
        continue;
      requeueLoadedNamEngine(*block);
      queued = true;
    }
  }
  if (queued) {
    juce::Logger::writeToLog("[Processor] NAM engines rebuilding for " + juce::String(wanted) +
                             (wanted == 1 ? " voice" : " voices"));
    bumpChainRevision();
  }
  return queued;
}

bool TONE3000Processor::changeVoiceRequirement(const std::function<bool()>& change) {
  // Armed before the lock: the audio thread needs chainMutex to run the
  // fade down.
  ChainEditFade fade(*this);
  bool rebuilding = false;
  {
    juce::ScopedLock lock(chainMutex);
    if (!change())
      return false;
    rebuilding = requeueNamEnginesForVoiceCount();
    bumpChainRevision();
  }
  if (rebuilding)
    fade.releaseWhenChainLoadsSettle();
  return true;
}

int TONE3000Processor::namEngineVoiceCount(const std::string& blockId) const {
  juce::ScopedLock lock(chainMutex);
  for (const auto& l : lanes)
    for (const auto& block : l)
      if (block->id == blockId)
        return block->type == ChainBlockType::NAM && block->loaded && block->namEngine != nullptr
                   ? block->namEngine->getVoiceCount()
                   : 0;
  return 0;
}

TONE3000Processor::~TONE3000Processor() {
  parameters.removeParameterListener("osEnabled", this);
  parameters.removeParameterListener("osFactor", this);
  for (const auto& paramId : presetParameterIds())
    parameters.removeParameterListener(paramId, this);
  // Stage jobs read the processor and re-arm the async update cancelled
  // below, so they stop first.
  supersedeStagedPreset();
  presetStagePool.removeAllJobs(true, 10000);
  cancelPendingUpdate();
  {
    juce::ScopedLock lock(stagedPresetLock);
    readyStagedPreset.reset();
  }

  releaseResources();

  // Clean up the lanes only when the processor is actually being destroyed
  {
    juce::ScopedLock lock(chainMutex);
    for (auto& l : lanes)
      l.clear();
  }

  juce::Logger::writeToLog("[Processor] Destructor called");

  // Clean up the logger to prevent leaks
  juce::Logger::setCurrentLogger(nullptr);
}

// #############
// JUCE SETTINGS
// #############
const juce::String TONE3000Processor::getName() const {
  return "TONE3000";
}

bool TONE3000Processor::acceptsMidi() const {
  // MIDI in feeds the mapping engine only (CC/note → parameter, see
  // MidiMapper); the plugin is still an audio effect, not a synth.
  return true;
}
bool TONE3000Processor::producesMidi() const {
  return false;
}
bool TONE3000Processor::isMidiEffect() const {
  return false;
}
double TONE3000Processor::getTailLengthSeconds() const {
  // The existing IR and DC allowance comes after the chain of repeats:
  //  - The longest loaded IR (reverb IRs run whole seconds; cab IRs sit far
  //    below the DC-blocker floor). Tracked lock-free in irTailBaseSamples
  //    (this potentially RT-adjacent query must not take the chain lock)
  //    and refreshed wherever the set of live IR engines changes (see
  //    refreshIrTailLength). IRs always convolve at the base rate, so the
  //    count is over kChainBaseSampleRate regardless of oversampling.
  //  - The 5 Hz first-order DC blocker decays over ~10 cycles (2 s); the
  //    reference NAM plugin reports the same allowance for VST3 tail checks.
  const double irTailSeconds = irTailBaseSamples.load() / kChainBaseSampleRate;
  const double dcBlockerTailSeconds = 10.0 / 5.0;
  return std::max(irTailSeconds, dcBlockerTailSeconds) + effectTailSeconds.load();
}

// Called only on chain edits with chainMutex held. A series of delays can
// extend each other's tails. Count both lanes conservatively so switching
// routes while rendering never shortens a bounce. Stop counting at -80 dB.
void TONE3000Processor::refreshEffectTailLength() {
  double seconds = 0.0;
  needsEffectTempo = false;
  for (const auto& blocks : lanes) {
    for (const auto& block : blocks) {
      if (!block->effect)
        continue;
      const auto& p = block->effectParams;
      // The wet path still runs during the power-off fade.
      needsEffectTempo |= p.fxSync > 0 && p.fxHost > 0;
      if (block->enabled)
        seconds += TimeEffects::tailSeconds(chainEffect(block->type), p);
    }
  }
  effectTailSeconds.store(static_cast<float>(seconds));
}

// The host program API (getNumPrograms and friends) lives in
// ProcessorPresets.cpp: it exposes the internal preset list as host programs,
// which is the only route MIDI program changes can take in VST3 hosts.

// #############################
// PREPARE A SINGLE CHAIN
// #############################
// Everything in a chain lives in the chain domain: chainSampleRate(), block
// sizes up to chainDomainBlockSize(). Host-rate changes only ever re-prepare
// because the domain block size depends on the host block size; oversampling
// changes re-prepare because the rate itself moves.
void TONE3000Processor::prepareChain(std::vector<std::unique_ptr<ChainBlock>>& blocks) {
  const int domainBlockSize = chainDomainBlockSize();
  const double chainRate = chainSampleRate();

  for (auto& block : blocks) {
    if (block->type == ChainBlockType::NAM) {
      if (block->namEngine != nullptr) {
        block->namEngine->prepare(domainBlockSize);
        DBG("NAM engine prepared for block: " << block->id);
      } else {
        DBG("Warning: NAM block " << block->id << " has no engine to prepare");
      }
    } else if (block->type == ChainBlockType::IR && block->convolverMono != nullptr) {
      // Convolvers always run at the base rate behind the block's island
      // (see ChainBlock::irBaseRateIsland), so their spec only tracks the
      // base block size (capped, see irConvolverBlockSizeFor), never the
      // oversampling factor.
      juce::dsp::ProcessSpec spec{kChainBaseSampleRate,
                                  static_cast<juce::uint32>(irConvolverBlockSize()), 2};
      block->convolverMono->prepare(spec);
      if (block->convolverStereo != nullptr)
        block->convolverStereo->prepare(spec);
      block->resetIr();

      // Reset normalization smoother to current gain to prevent jumps on re-prepare
      if (block->loaded) {
        block->irNormalizationSmoother.reset(chainRate, 0.05f);
        block->irNormalizationSmoother.setCurrentAndTargetValue(block->irNormalizationGainLinear);
      }

      DBG("IR convolvers re-prepared for block: " << block->id);
    }

    // Every IR block keeps its base-rate island in step with the live factor
    // (bypass at ×1). Prepared even while unloaded; a later engine apply
    // re-prepares anyway, this just keeps the invariant simple.
    if (block->type == ChainBlockType::IR)
      block->irBaseRateIsland.prepare(chainOversampleFactor.load(),
                                      juce::jmax(1, chainBaseBlockSize()));

    prepareBlockForChainRate(*block, true);
  }
}

void TONE3000Processor::prepareBlockForChainRate(ChainBlock& block, bool preparingLane) {
  const double chainRate = chainSampleRate();
  block.eq.prepare(chainRate);
  block.spectrum.prepare(chainRate);
  if (isEffect(block.type)) {
    if (!block.effect)
      block.effect = std::make_unique<TimeEffects>();
    block.effect->prepare(chainEffect(block.type), chainRate);
  } else if (!preparingLane) {
    // Reused models keep their current gains across undo/preset recalls.
    // Newly loaded models initialise them when the engine is installed.
    return;
  }

  // Initialize per-block smoothers (input gain, output gain, mix, NAM
  // normalization). The RT path only ever calls setTargetValue on these;
  // reset() belongs here and in the model-apply path, never per block.
  block.inputGainSmoother.reset(chainRate, 0.05f);
  block.outputGainSmoother.reset(chainRate, 0.05f);
  block.mixSmoother.reset(chainRate, 0.05f);
  block.fxInputWidth.reset(chainRate, kWetFadeSeconds);
  block.fxInputWidth.setCurrentAndTargetValue(0.0f);
  block.namNormalizationSmoother.reset(chainRate, 0.05f);
  // Model gains follow the existing ramp on first process. An effect is
  // ready immediately, including when a saved rig restores a non-unity trim.
  const auto initialGain = [&](float level) {
    return block.effect ? juce::Decibels::decibelsToGain((level - 0.5f) * 48.0f) : 1.0f;
  };
  block.inputGainSmoother.setCurrentAndTargetValue(initialGain(block.inputGainNormalized));
  block.outputGainSmoother.setCurrentAndTargetValue(initialGain(block.outputGainNormalized));
  block.mixSmoother.setCurrentAndTargetValue(block.mixNormalized);
  block.namNormalizationSmoother.setCurrentAndTargetValue(1.0f);
  block.wetFadeGain.reset(chainRate, kWetFadeSeconds);
  block.wetFadeGain.setCurrentAndTargetValue(block.enabled ? 1.0f : 0.0f);
  block.swapWetMuteGain.reset(chainRate, kSwitchFadeSeconds);
  block.swapWetMuteGain.setCurrentAndTargetValue(1.0f);
}

// See the declaration. Every lane is scanned regardless of stereo mode:
// counting a disabled right lane's IR is a harmless over-report, and it means
// stereo toggles can never truncate a host's tail rendering mid-session.
void TONE3000Processor::refreshIrTailLength() {
  refreshEffectTailLength();
  int maxSamples = 0;
  for (const auto& l : lanes)
    for (const auto& b : l)
      if (b->type == ChainBlockType::IR && b->convolverMono != nullptr)
        maxSamples = std::max(maxSamples, b->irLengthBaseSamples);
  irTailBaseSamples.store(maxSamples);
}

// Peak absolute sample across the buffer's first `numChannels` channels.
static float bufferPeak(const juce::AudioBuffer<float>& buffer, int numChannels, int numSamples) {
  float peak = 0.0f;
  for (int ch = 0; ch < numChannels; ++ch) {
    const auto* data = buffer.getReadPointer(ch);
    for (int i = 0; i < numSamples; ++i)
      peak = std::max(peak, std::abs(data[i]));
  }
  return peak;
}

// Main-stage level as a linear gain: 0.5 = unity, full range ±24 dB.
static float mainStageGain(float level) {
  return juce::Decibels::decibelsToGain((level - 0.5f) * 48.0f);
}

// Stereo input = stereo main bus, minus the standalone case where it isn't
// really: a mono input device. Pure capability; the input-mode selection
// doesn't affect it (the UI needs the button to stay visible so the user can
// cycle back to stereo). Stereo output is the same idea on the way out: a
// mono host bus or a one-channel output device can't reproduce a stereo
// image, so Spread stays idle (the UI greys it out) and stereo chains are
// summed to mono (see processImageStage; the UI shows a MONO chip). Both
// reported through getChainState, so bump the revision on change.
void TONE3000Processor::updateStereoIoDetection() {
  const bool stereoIn = getMainBusNumInputChannels() >= 2 && !standaloneMonoInput.load();
  const bool stereoOut = getMainBusNumOutputChannels() >= 2 && !standaloneMonoOutput.load();
  const bool inChanged = stereoInputDetected.exchange(stereoIn) != stereoIn;
  const bool outChanged = stereoOutputDetected.exchange(stereoOut) != stereoOut;
  if (inChanged || outChanged)
    bumpChainRevision();
}

void TONE3000Processor::setInputMode(InputMode mode) {
  if (mode == getInputMode())
    return;

  // A change into or out of dual mono moves the NAM voice requirement, so
  // the engines rebuild under a held mute (changeVoiceRequirement): the
  // fold, the stereo-IR routing and the Spread gate all flip under it, and
  // the chain glides back in once the rebuilt engines have landed. Other
  // mode changes are a plain fold switch: no fade, no dip for a Left ↔ Right
  // pick.
  const bool revoice = (mode == InputMode::DualMono) != (getInputMode() == InputMode::DualMono);
  const auto apply = [&] {
    if (isStereoFeed(mode) && branchNeedsMonoInput()) {
      // The UI hides the options; this guards MIDI/stale callers. Mono mode
      // takes any feed; entering stereo mode re-enforces the pick
      // (enforceBranchInputMode).
      DBG("setInputMode: stereo feed unavailable while the chain is branched");
      return false;
    }
    inputMode.store(static_cast<int>(mode));
    return true;
  };
  if (revoice) {
    if (!changeVoiceRequirement(apply))
      return;
  } else {
    juce::ScopedLock lock(chainMutex);
    if (!apply())
      return;
    bumpChainRevision();
  }
  DBG("Input mode: " << inputModeToString(mode));
}

void TONE3000Processor::setSpreadPre(bool pre) {
  if (isSpreadPre() == pre)
    return;
  changeVoiceRequirement([&] {
    if (isSpreadPre() == pre)
      return false;
    pushChainHistory();
    spreadPre.store(pre);
    return true;
  });
  DBG("Spread placement: " << (pre ? "pre" : "post"));
}

int TONE3000Processor::preVoiceWarmupSamples() const {
  int chainFrames = 0;
  for (const auto& l : lanes)
    for (const auto& block : l)
      if (block->type == ChainBlockType::NAM && block->loaded && block->namEngine != nullptr &&
          block->namEngine->getVoiceCount() > 1)
        chainFrames = juce::jmax(chainFrames, block->namEngine->getWarmupFrames());
  if (chainFrames == 0)
    return 0;
  const double hostSamples = chainFrames * hostSampleRate / chainSampleRate();
  return static_cast<int>(std::ceil(hostSamples)) + 2 * juce::jmax(1, maxBlockSize) + 64;
}

// Once per callback, before the chain stage: where Spread Pre's second
// voice stands, and from it how the engines run and what the bus carries.
void TONE3000Processor::resolvePreVoices() {
  const bool want = rtSpreadPre && cacheSpreadEnabled;
  if (!rtSpreadPre) {
    // Placement, chain mode and rig changes all land on a muted or freshly
    // prepared chain, so the voice can simply be dropped.
    preVoices = PreVoices::Asleep;
  } else if (preVoices == PreVoices::Asleep) {
    if (want) {
      preVoices = PreVoices::Warming;
      preVoiceCountdown = preVoiceWarmupSamples();
    }
  } else if (preVoices == PreVoices::Warming) {
    if (!want)
      preVoices = PreVoices::Asleep;
  } else if (want || spread.isRunning()) {
    // Awake and in use: the wait to sleep starts when the double is gone.
    preVoiceCountdown = preVoiceWarmupSamples();
  } else if (preVoiceCountdown <= 0) {
    preVoices = PreVoices::Asleep;
  }
  if (preVoices == PreVoices::Warming && preVoiceCountdown <= 0)
    preVoices = PreVoices::Awake;

  rtNamVoices = rtDualMono || preVoices == PreVoices::Awake ? NamEngine::Voices::Two
                : preVoices == PreVoices::Warming           ? NamEngine::Voices::Warming
                                                            : NamEngine::Voices::One;
  rtTwoVoices = rtDualMono || (want && preVoices == PreVoices::Awake);
}

// After the chain stage: the engines just ran `numSamples` in the resolved
// mode, which is what the warm-up and the wait to sleep count.
void TONE3000Processor::advancePreVoices(int numSamples) {
  if (preVoices != PreVoices::Asleep && preVoiceCountdown > 0)
    preVoiceCountdown -= numSamples;
}

// Physical group delay of a ChainBoundaryResampler at this host rate, in
// host samples. GetLatency() only counts the warm-up prefill and misses the
// residual group delay of the two Lanczos kernels (2-5 samples, growing with
// the rate ratio), so an impulse is run through a scratch boundary and the
// peak located: exact by construction, and cheap enough for prepareToPlay.
static int measureChainBoundaryLatency(double hostRate, int blockSize) {
  ChainBoundaryResampler probe(kChainBaseSampleRate);
  probe.Reset(hostRate, blockSize);

  const int total = ((probe.GetLatency() + 2 * blockSize) / blockSize + 1) * blockSize;
  juce::AudioBuffer<float> in(2, total), out(2, total);
  in.clear();
  out.clear();
  in.setSample(0, 0, 1.0f);
  in.setSample(1, 0, 1.0f);

  auto identity = [](float** inputs, float** outputs, int frames) {
    juce::FloatVectorOperations::copy(outputs[0], inputs[0], frames);
    juce::FloatVectorOperations::copy(outputs[1], inputs[1], frames);
  };
  for (int offset = 0; offset < total; offset += blockSize) {
    float* ins[2] = {in.getWritePointer(0, offset), in.getWritePointer(1, offset)};
    float* outs[2] = {out.getWritePointer(0, offset), out.getWritePointer(1, offset)};
    probe.ProcessBlock(ins, outs, blockSize, identity);
  }

  int peak = 0;
  float best = 0.0f;
  const float* y = out.getReadPointer(0);
  for (int i = 0; i < total; ++i)
    if (std::abs(y[i]) > best) {
      best = std::abs(y[i]);
      peak = i;
    }
  return peak;
}

// Tone-stack corners are fixed by design, but hosts can run rates low enough
// to put them above Nyquist (clap-validator probes 1234.5678 Hz, where even
// the 1 kHz mid peak is out of range) and JUCE's bilinear designs return
// unstable coefficients there (the guarding jassert compiles out in release,
// and the filter output runs away to ±inf). Pin the corner just under
// Nyquist instead: magnitude response degrades gracefully, stability holds.
static float clampBelowNyquist(double sampleRate, float frequency) {
  return juce::jmin(frequency, static_cast<float>(sampleRate * 0.49));
}

// #############################
// PREPARATIONS BEFORE RT THREAD
// #############################
void TONE3000Processor::prepareToPlay(double sampleRate, int samplesPerBlock) {
  hostSampleRate = sampleRate;
  maxBlockSize = samplesPerBlock;

  tuner.prepare(sampleRate);

  // CPU readout: proportion of the callback budget spent in processBlock.
  loadMeasurer.reset(sampleRate, samplesPerBlock);

  juce::Logger::writeToLog("[Processor] prepareToPlay: sampleRate=" + juce::String(sampleRate) +
                           ", samplesPerBlock=" + juce::String(samplesPerBlock));

  // Prime the cached parameter values from the resolved atomics.
  updateCachedParameters();


  // Detect mono input/output devices in the standalone app. The device
  // restarts (and re-runs prepareToPlay) whenever the user changes the audio
  // setup, so this stays in sync with the selected device. Hosts (VST3/AU)
  // never take this path; channel layouts there come from the bus
  // configuration.
  standaloneMonoInput.store(false);
  standaloneMonoOutput.store(false);
#if !HEADLESS && JucePlugin_Build_Standalone && ! JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP
  if (wrapperType == wrapperType_Standalone) {
    if (auto* holder = juce::StandalonePluginHolder::getInstance())
      if (auto* device = holder->deviceManager.getCurrentAudioDevice()) {
        standaloneMonoInput.store(device->getActiveInputChannels().countNumberOfSetBits() == 1);
        standaloneMonoOutput.store(device->getActiveOutputChannels().countNumberOfSetBits() ==
                                   1);
      }
  }
#endif

  updateStereoIoDetection();

  // Chain-domain resampling boundary.
  // Engaged whenever the host rate differs from the chain base rate, even
  // for an empty chain, so reported latency is a constant per host rate and
  // chain edits never trigger a PDC change. At a 48k host the boundary is
  // dropped entirely and the chain stage runs directly on the host buffer.
  const bool boundaryNeeded = std::abs(sampleRate - kChainBaseSampleRate) > 0.1;
  // Reset with unchanged dimensions clears the previous samples but keeps
  // the fractional sample position. A fresh transport must start at the
  // same phase, especially for waveform matching in the pitch effects.
  chainBoundary.reset();
  if (boundaryNeeded) {
    const double ratio = sampleRate / kChainBaseSampleRate;
    // Reset primes both resamplers using block-sized scratch. At startup
    // GetNumSamplesRequiredFor(n) needs at most A + 2 + n * inRate / outRate
    // samples per stage. Work back from one host output, even for tiny blocks.
    const int warmup =
        static_cast<int>(std::ceil(1.0 + (kBoundaryFilterSize + 2) * (1.0 + ratio)));
    chainBoundaryCapacity = juce::jmax(samplesPerBlock, warmup);
    // GetLatency omits the Lanczos group delay. Use the same safe scratch
    // size for the impulse probe and the live resampler.
    chainBoundaryLatency = measureChainBoundaryLatency(sampleRate, chainBoundaryCapacity);
    chainBoundary = std::make_unique<ChainBoundaryResampler>(kChainBaseSampleRate);
    chainBoundary->Reset(sampleRate, chainBoundaryCapacity);
  } else {
    chainBoundaryLatency = 0;
  }
  // The oversampler is minimum-phase (zero reported latency), so the boundary
  // and a powered pitch shifter are the only latency sources at any factor.
  pitchShift.prepare(sampleRate, juce::jmax(1, samplesPerBlock));
  updateLatency();
  DBG("Chain boundary " << (boundaryNeeded ? "engaged" : "bypassed")
      << " (latency: " << chainBoundaryLatency << " samples)");

  // Chain oversampler.
  // Resolve the requested factor before anything chain-domain is sized: the
  // domain block size and rate both depend on it. Hosts re-run prepareToPlay
  // freely, so this also picks up a factor restored from session state.
  // Prepare every engine in every lane for the chain domain (fixed rate; the
  // domain block size depends on the host rate/block size).
  {
    juce::ScopedLock lock(chainMutex);
    chainOversampleFactor.store(resolvedOversampleFactor());
    chainOversampler.prepare(chainOversampleFactor.load(), juce::jmax(1, chainBaseBlockSize()));
    DBG("Chain oversampling ×" << chainOversampleFactor.load() << " (chain rate: "
        << chainSampleRate() << " Hz)");

    for (auto& l : lanes) {
      // Restore-time loads can land before the host resolves the saved
      // factor here. prepare() cannot change an engine's phase count.
      // In-flight loads already have a factor guard at installation.
      for (auto& block : l) {
        if (block->type == ChainBlockType::NAM && block->loaded && !block->modelLoading &&
            block->namEngine != nullptr &&
            block->namEngine->getOversampleFactor() != chainOversampleFactor.load()) {
          block->loaded = false;
          block->modelLoading = true;
          queueActiveModelLoad(*block);
        }
      }
      prepareChain(l);
    }
  }

  juce::dsp::ProcessSpec spec{sampleRate, static_cast<juce::uint32>(samplesPerBlock), 2};
  bassFilter.prepare(spec);
  midFilter.prepare(spec);
  trebleFilter.prepare(spec);
  dcBlocker.prepare(spec);
  spread.prepare(sampleRate, samplesPerBlock);
  spreadCorrelation.prepare(sampleRate);
  spreadCorrelationLive = false;
  preVoices = PreVoices::Asleep;
  preVoiceCountdown = 0;
  stereoOffset.prepare(sampleRate, samplesPerBlock);
  autoOffset.prepare(sampleRate);
  inputGate.prepare(sampleRate);

  // Chain-edit fade: host-rate. Primed audible normally, but a device can
  // start while a fade session holds the chain (launch: state restore arms
  // the mute, then the audio device opens while models still load). Priming
  // to 1 then would blast the half-loaded chain for the glide-down; honor
  // the pending mute instead and mark it landed (pre-callback, so snapping
  // is safe; this also unblocks any requester waiting out a device
  // restart).
  chainEditFadeGain.reset(sampleRate, kWetFadeSeconds);
  const bool editFadeHeld = chainEditFadePending.load();
  chainEditFadeGain.setCurrentAndTargetValue(editFadeHeld ? 0.0f : 1.0f);
  if (editFadeHeld)
    chainEditFadeDone.store(true);

  // Output-stage gain, primed from the current parameters so a restored
  // session doesn't glide in from the wrong level, and from the tuner mute so
  // a re-prepare while muted (rate / buffer change, device switch) doesn't
  // blast the output for the glide down.
  outputGainSmoother.reset(sampleRate, 0.02);
  outputGainSmoother.setCurrentAndTargetValue(tunerMuteActive() ? 0.0f : mainStageGain(cacheOutputLevel));

  // Post-chain image matrix (balance × pan, or the mono fold): 20 ms ramps,
  // primed from the current parameters and rig so a restored session doesn't
  // fade in from the wrong image, chain balance or fold. The same gain
  // resolution as processImageStage (stereoOutputDetected was just updated
  // above).
  {
    bool merged = false;
    {
      juce::ScopedLock lock(chainMutex);
      merged = chainMerge.active;
    }
    const bool stereoRig = stereoOutputDetected.load();
    const auto g = imageStageGains(resolveBusImage(stereoEnabled.load(), merged, dualMonoEngaged(),
                                                   cacheSpreadEnabled && stereoRig),
                                   stereoRig);
    for (auto* smoother : {&imageGainLtoL, &imageGainLtoR, &imageGainRtoL, &imageGainRtoR})
      smoother->reset(sampleRate, 0.02);
    imageGainLtoL.setCurrentAndTargetValue(g.lToL);
    imageGainLtoR.setCurrentAndTargetValue(g.lToR);
    imageGainRtoL.setCurrentAndTargetValue(g.rToL);
    imageGainRtoR.setCurrentAndTargetValue(g.rToR);
  }

  // First-order high-pass at 5 Hz: removes DC offset from nonlinear NAM models
  // while staying audibly and phase-wise transparent down to the lowest bass
  // fundamentals (matches the reference NeuralAmpModelerPlugin behavior).
  *dcBlocker.state =
      *juce::dsp::IIR::Coefficients<float>::makeFirstOrderHighPass(sampleRate, 5.0f);

  bassFilter.reset();
  midFilter.reset();
  trebleFilter.reset();
  dcBlocker.reset();

  // Scratch buffers, sized once here; the RT path never resizes them.
  {
    juce::ScopedLock lock(chainMutex);
    prepareChainDomainBuffers();
  }
  chainScratchChannel.setSize(1, samplesPerBlock, false, false, true);
  chainScratchChannel.clear();

  // (Re)start the worker pool with the new callback geometry. It idles until
  // a callback actually forks (lanes or NAM phases); starting it here
  // unconditionally keeps the multi-core toggle a pure dispatch gate.
  rtWorkerPool.start(sampleRate, samplesPerBlock);

  // Tone stack coefficients at the real host rate (the construction-time
  // seeds are unity at 48 kHz).
  updateEqCoefficients();
}

// #################
// RELEASE RESOURCES
// #################
void TONE3000Processor::releaseResources() {
  juce::Logger::writeToLog("[Processor] releaseResources() called");

  // The worker pool only lives while the host is running audio callbacks
  // (prepareToPlay restarts it). Stopping here also guarantees no worker
  // outlives the buffers/lanes a stale job could reference.
  rtWorkerPool.stop();

  // Chain blocks are plugin state, not audio resources: they persist across
  // release/prepare cycles and are cleared only when the plugin is destroyed
  // or the user asks.
  
  // Only reset the audio processing components, not the plugin state
  bassFilter.reset();
  midFilter.reset();
  trebleFilter.reset();
  dcBlocker.reset();
  inputGate.reset();
}

bool TONE3000Processor::isBusesLayoutSupported(const BusesLayout& layouts) const {
  if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono() &&
      layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
    return false;

#if !JucePlugin_IsSynth
  if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
    return false;
#endif

  return true;
}

// ######################
// UPDATE EQ COEFFICIENTS
// ######################
// Voicing follows the reference NeuralAmpModelerPlugin tone stack
// (BasicNamToneStack, https://github.com/sdatkinson/NeuralAmpModelerPlugin):
// knobs run 0-10 with 5 flat, each band maps linearly to dB with its own
// sweep (bass ±20 dB, mid ±15 dB, treble ±10 dB), and the mid bell widens
// when boosting (Q 0.7 vs 1.5) so pushed mids don't turn honky.
void TONE3000Processor::updateEqCoefficients() {
  const double rate = getSampleRate();
  const float bassDb = 4.0f * (cacheBassTone - 5.0f);
  const float midDb = 3.0f * (cacheMidTone - 5.0f);
  const float trebleDb = 2.0f * (cacheTrebleTone - 5.0f);

  *bassFilter.state = *juce::dsp::IIR::Coefficients<float>::makeLowShelf(
      rate, clampBelowNyquist(rate, 150.0f), 0.707f,
      juce::Decibels::decibelsToGain(bassDb));
  *midFilter.state = *juce::dsp::IIR::Coefficients<float>::makePeakFilter(
      rate, clampBelowNyquist(rate, 425.0f), midDb < 0.0f ? 1.5f : 0.7f,
      juce::Decibels::decibelsToGain(midDb));
  *trebleFilter.state = *juce::dsp::IIR::Coefficients<float>::makeHighShelf(
      rate, clampBelowNyquist(rate, 1800.0f), 0.707f,
      juce::Decibels::decibelsToGain(trebleDb));
}

// ######################
// GLOBAL 3-BAND TONE STACK
// ######################
// Runs once per block, after the DC blocker (post-chain). Skipped entirely
// while powered off; filters reset on re-enable so no stale state rings in.
void TONE3000Processor::processToneStack(juce::AudioBuffer<float>& buffer) {
  if (cacheToneEqEnabled) {
    T3K_PROFILE_STAGE("ToneStack");
    if (!toneEqWasEnabled) {
      bassFilter.reset();
      midFilter.reset();
      trebleFilter.reset();
    }
    if (eqParamsDirty) {
      updateEqCoefficients();
      eqParamsDirty = false;
    }

    juce::dsp::AudioBlock<float> eqBlock(buffer);
    juce::dsp::ProcessContextReplacing<float> eqContext(eqBlock);
    bassFilter.process(eqContext);
    midFilter.process(eqContext);
    trebleFilter.process(eqContext);
  }
  toneEqWasEnabled = cacheToneEqEnabled;
}

// ####################
// UPDATE CACHED PARAMS
// ####################
void TONE3000Processor::updateCachedParameters() {
  constexpr float epsilon = 1e-5f;

  // Plain atomic loads; the string-keyed lookups happened once in
  // resolveParamRefs(). `tone` marks the tone-stack floats whose changes
  // must dirty the EQ coefficients.
  auto updateFloat = [&](float& cached, const std::atomic<float>* param, bool tone = false) {
    const float value = param->load();
    if (std::abs(value - cached) > epsilon) {
      cached = value;
      if (tone)
        eqParamsDirty = true;
    }
  };

  updateFloat(cacheInputLevel, paramRefs.inputLevel);
  updateFloat(cacheOutputLevel, paramRefs.outputLevel);
  updateFloat(cacheOutputBalance, paramRefs.outputBalance);
  updateFloat(cacheSpreadOffset, paramRefs.spreadOffset);
  updateFloat(cacheSpreadWobble, paramRefs.spreadWobble);
  updateFloat(cacheSpreadCrossover, paramRefs.spreadCrossover);
  updateFloat(cacheAlignOffset, paramRefs.alignOffset);
  updateFloat(cacheAlignWobble, paramRefs.alignWobble);
  updateFloat(cacheAlignCrossover, paramRefs.alignCrossover);
  updateFloat(cacheChainPanLeft, paramRefs.chainPanLeft);
  updateFloat(cacheChainPanRight, paramRefs.chainPanRight);
  updateFloat(cacheBassTone, paramRefs.toneBass, true);
  updateFloat(cacheMidTone, paramRefs.toneMid, true);
  updateFloat(cacheTrebleTone, paramRefs.toneTreble, true);
  updateFloat(cacheGateThreshold, paramRefs.gateThreshold);
  updateFloat(cacheGateRelease, paramRefs.gateRelease);
  updateFloat(cacheGateHold, paramRefs.gateHold);
  updateFloat(cacheGateRange, paramRefs.gateRange);
  updateFloat(cacheTargetLoudness, paramRefs.targetLoudness);
  updateFloat(cacheInputCalibrationLevel, paramRefs.inputCalibrationLevel);

  auto loadBool = [](const std::atomic<float>* param) { return param->load() > 0.5f; };
  cacheCalibrateInput = loadBool(paramRefs.calibrateInput);
  cacheGateEnabled = loadBool(paramRefs.gateEnabled);
  cacheToneEqEnabled = loadBool(paramRefs.toneEqEnabled);
  cacheSpreadEnabled = loadBool(paramRefs.spreadEnabled);
  cacheSpreadWobbleEnabled = loadBool(paramRefs.spreadWobbleEnabled);
  cacheSpreadCrossoverEnabled = loadBool(paramRefs.spreadCrossoverEnabled);
  cacheSpreadDiffuseEnabled = loadBool(paramRefs.spreadDiffuseEnabled);
  cacheAlignEnabled = loadBool(paramRefs.alignEnabled);
  cacheAlignWobbleEnabled = loadBool(paramRefs.alignWobbleEnabled);
  cacheAlignCrossoverEnabled = loadBool(paramRefs.alignCrossoverEnabled);
  cacheAlignDiffuseEnabled = loadBool(paramRefs.alignDiffuseEnabled);
  cacheChainSoloLeft = loadBool(paramRefs.chainSoloLeft);
  cacheChainSoloRight = loadBool(paramRefs.chainSoloRight);
  cacheChainInvertLeft = loadBool(paramRefs.chainInvertLeft);
  cacheChainInvertRight = loadBool(paramRefs.chainInvertRight);

  // Pitch shift, in the engine's units. STEP rounds the shift to whole
  // semitones here, so the engine never sees the toggle and a host that
  // automates the knob with STEP on still gets semitones. The choice's raw
  // value is already denormalised (stored as a float); round so it lands
  // exactly on its step. The tonality knob's top end means off.
  cachePitchEnabled = loadBool(paramRefs.pitchEnabled);
  const float semitones = paramRefs.pitchSemitones->load();
  cachePitch.semitones = loadBool(paramRefs.pitchStep) ? std::round(semitones) : semitones;
  const float tonalityHz = paramRefs.pitchTonality->load();
  cachePitch.tonalityHz = tonalityHz < PitchShift::kTonalityOffHz ? tonalityHz : 0.0f;
  cachePitch.window =
      PitchShift::windowFromIndex(static_cast<int>(std::lround(paramRefs.pitchWindow->load())));
  cachePitch.mix = paramRefs.pitchMix->load();
}

// ##########################
// RT PROCESS A SINGLE CHAIN
// ##########################
// Warming feeds both NAM voices from channel 0. Start with the same mid
// signal as a single voice, then open the image with Spread. The block's
// dry copy stays intact for mix and bypass fades.
static void feedEffectReturn(juce::AudioBuffer<float>& buffer, juce::LinearSmoothedValue<float>& width,
                             bool twoVoices, bool spreadActive) {
  auto* left = buffer.getWritePointer(0);
  auto* right = buffer.getWritePointer(1);
  const int count = buffer.getNumSamples();
  if (!twoVoices) {
    width.setCurrentAndTargetValue(0.0f);
    juce::FloatVectorOperations::add(left, right, count);
    juce::FloatVectorOperations::multiply(left, 0.5f, count);
    return;
  }
  width.setTargetValue(spreadActive ? 1.0f : 0.0f);
  if (!width.isSmoothing() && spreadActive)
    return;
  for (int i = 0; i < count; ++i) {
    const float side = 0.5f * (left[i] - right[i]) * (1.0f - width.getNextValue());
    left[i] -= side;
    right[i] += side;
  }
}

// Runs the per-block chain loop on `buffer`. The buffer may be mono (a single side in stereo
// mode) or 1-2 channels (mono mode). All per-channel work is keyed on buffer.getNumChannels().
// Must be called while holding chainMutex.
bool TONE3000Processor::processLane(ChainSide side, juce::AudioBuffer<float>& buffer,
                                   bool stereoFx) {
  T3K_PROFILE_STAGE("Chain", side == ChainSide::Right ? 1 : 0);
  Lane& blocks = lane(side);
  juce::AudioBuffer<float>& dryScratch = laneDryScratch[static_cast<size_t>(laneIndex(side))];
  const int numSamples = buffer.getNumSamples();
  const int numChannels = buffer.getNumChannels();

  // Blocks ahead of this index have an enabled+loaded NAM downstream. Used twice: a stereo IR
  // is only worth processing in true stereo when there is no NAM downstream to collapse the
  // image back to mono, and NAM blocks *before* this index hand off at calibrated output level
  // (see the post-model gain stage below) while the last one keeps loudness normalization.
  const int lastNamIndex = midChainLimit(side);

  for (int idx = 0; idx < static_cast<int>(blocks.size()); ++idx) {
    const auto& block = blocks[idx];
    if (block->type == ChainBlockType::INSERT) {
      continue;  // Insert block is pass-through, no audio effect
    }

    // Wet-path fade (see ChainBlock.h): power toggles and pending engine
    // swaps glide the block's wet mix to silence instead of splicing the
    // waveform. Bypass-bound transitions ride wetFadeGain (output crossfades
    // toward dry); engine swaps ride swapWetMuteGain (wet term mutes, the
    // dry share of the user's mix holds and never exposes the un-processed
    // input). A disabled block keeps processing until the glide reaches
    // bypass, then is skipped like any disabled block.
    const bool swapPending = block->swapFadePending.load();
    const bool muteSwap = swapPending && block->swapMuteWet.load();
    const bool wantsWet = block->enabled && !(swapPending && !muteSwap);
    block->wetFadeGain.setTargetValue(block->loaded && wantsWet ? 1.0f : 0.0f);
    block->swapWetMuteGain.setTargetValue(muteSwap ? 0.0f : 1.0f);
    const bool wetSilent =
        !block->wetFadeGain.isSmoothing() && block->wetFadeGain.getCurrentValue() <= 0.001f;
    if (wetSilent)
      block->swapFadeDone.store(true);  // a waiting requester may splice now

    if (block->effect && block->effectGeneration != rtEffectGeneration) {
      block->effect->reset();
      block->effectGeneration = rtEffectGeneration;
    }
    if (!block->loaded || (!wantsWet && wetSilent)) {
      // Not processing: park the block's meters at the floor. The EQ view can
      // still be open, so keep its analyzer fed with the pass-through audio.
      block->inputMeterDb.store(-60.0f);
      block->outputMeterDbL.store(-60.0f);
      block->outputMeterDbR.store(-60.0f);
      if (block->spectrum.isEnabled())
        block->spectrum.pushSamples(buffer.getReadPointer(0),
                                    numChannels > 1 ? buffer.getReadPointer(1) : nullptr,
                                    numSamples, rtTwoVoices);
      continue;
    }

    T3K_PROFILE_STAGE(block->effect ? "EffectBlock" :
                      block->type == ChainBlockType::NAM ? "NamBlock" : "IrBlock", idx);
    // Prepare dry copy before processing for mix (reuse the lane's scratch)
    jassert(dryScratch.getNumChannels() >= numChannels);
    jassert(dryScratch.getNumSamples() >= numSamples);
    dryScratch.copyFrom(0, 0, buffer, 0, 0, numSamples);
    if (numChannels > 1) {
      dryScratch.copyFrom(1, 0, buffer, 1, 0, numSamples);
    }

    // Per-block input gain (0.5 == unity, ±24 dB), applied after the dry copy
    // so Mix still blends against the untouched signal; this drives the
    // block's DSP harder/softer like a drive control. The block input meter
    // reads the post-gain signal (what the model actually receives).
    {
      const float inputGainDbBlock = (block->inputGainNormalized - 0.5f) * 48.0f;
      block->inputGainSmoother.setTargetValue(juce::Decibels::decibelsToGain(inputGainDbBlock));

      float blockInputPeak = 0.0f;
      auto* left = buffer.getWritePointer(0);
      auto* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;
      for (int i = 0; i < numSamples; ++i) {
        const float g = block->inputGainSmoother.getNextValue();
        left[i] *= g;
        blockInputPeak = std::max(blockInputPeak, std::abs(left[i]));
        if (right) {
          right[i] *= g;
          blockInputPeak = std::max(blockInputPeak, std::abs(right[i]));
        }
      }

      // EQ in the PRE position: between the block's input gain and its model,
      // shaping what drives the amp/IR. Skipped entirely when flat/bypassed
      // (or in the default post position; see the POST stage below).
      if (block->eq.isPre() && block->eq.isActive()) {
        block->eq.process(buffer);
        // Re-measure so the input meter still reads what the model receives.
        blockInputPeak = bufferPeak(buffer, numChannels, numSamples);
      }

      const float blockInputDb =
          blockInputPeak > 0.0f ? juce::Decibels::gainToDecibels(blockInputPeak) : -60.0f;
      block->inputMeterDb.store(std::max(-60.0f, blockInputDb));
    }

    if (block->effect) {
      // Auto-align needs the direct path. Keep the EQ, gains and ramps
      // running so a fully wet effect cannot leak dry audio on resume.
      if (!rtSkipEffects) {
        block->effect->process(buffer, block->effectParams, rtHostBpm, rtDualMono || !rtStereoRig);
        // Moving a pitch pedal must not switch a stereo cab's Post source
        // from left to mid. Keep any earlier stereo return intact.
        if (!stereoFx && numChannels == 2 &&
            (block->mixNormalized > 0 || block->mixSmoother.getCurrentValue() > 0) &&
            block->effect->needsStereoFeed(rtSpreadPre))
          stereoFx = true;
      }
    } else if (block->type == ChainBlockType::NAM) {
      // NAM Processing (the engine runs at the chain rate, no per-block resampling)
      try {
        jassert(numSamples <= dryScratch.getNumSamples());

        if (block->namEngine == nullptr) {
          DBG("Warning: NAM block " << block->id << " has no engine - skipping");
          continue;
        }

        const bool two = rtNamVoices == NamEngine::Voices::Two && block->namEngine->getVoiceCount() > 1;
        if (stereoFx && !rtDualMono) {
          feedEffectReturn(buffer, block->fxInputWidth, two, rtTwoVoices);
        } else if (two && rtSpreadPre) {
          // A dry or bypassed effect passes both Pre channels straight
          // through. Start its next wet fade at that same width, even
          // if the voices woke up while the effect was bypassed.
          if (block->fxInputWidth.isSmoothing())
            feedEffectReturn(buffer, block->fxInputWidth, true, true);
          else
            block->fxInputWidth.setCurrentAndTargetValue(1.0f);
        }

        // Calculate additional calibration gain for this specific NAM block
        float calibrationGain = 1.0f;
        if (cacheCalibrateInput && block->namEngine->hasInputLevel()) {
          const double modelInputLevel = block->namEngine->getInputLevel();
          const double calibrationAdjustmentDb = cacheInputCalibrationLevel - modelInputLevel;
          calibrationGain = juce::Decibels::decibelsToGain(static_cast<float>(calibrationAdjustmentDb));
        }

        // Apply calibration gain to the buffer
        if (calibrationGain != 1.0f) {
          buffer.applyGain(0, 0, numSamples, calibrationGain);
          if (numChannels > 1) {
            buffer.applyGain(1, 0, numSamples, calibrationGain);
          }
        }

        // Process with the NAM engine: channel 0 through the model, fanned
        // out to channel 1, or with two voices (rtNamVoices, a two-voice
        // engine) each channel through its own voice. With multi-core on, the
        // engine forks its voice × phase instances across the worker pool
        // (rtPhasePool, resolved per callback); nested inside a lane fork
        // this is the pool's supported one-deep nesting (two voices never
        // nest: they only run in mono chain mode, which has no lane fork).
        // Null = instances run serially on this thread.
        block->namEngine->process(buffer, rtPhasePool, rtNamVoices);
        // After a fully wet mono amp the return no longer carries stereo
        // information. A later stereo IR keeps its usual left-channel feed
        // into post-chain Spread, just as it does without the effect.
        if (stereoFx && !two && block->mixNormalized == 1.0f &&
            block->mixSmoother.getCurrentValue() == 1.0f && wantsWet &&
            block->wetFadeGain.getCurrentValue() == 1.0f)
          stereoFx = false;

        // Post-model gain: calibrated hand-off OR loudness normalization,
        // never both; they have contradictory goals (reproduce the capture
        // rig's true level vs. make every capture equally loud).
        //
        // Calibrated hand-off applies only mid-chain (another NAM downstream)
        // when calibration is on and the model carries output_level_dbu.
        // Gain = model output dBu - user's calibration dBu converts the
        // model's output back into the user's analog reference frame; the
        // downstream NAM's input calibration then converts from that frame
        // into its own model's, so the user's setting cancels and the
        // hand-off carries exactly the level of physically plugging device A
        // into device B. Normalizing mid-chain instead would wreck the drive
        // level into the next model that calibration exists to preserve.
        //
        // The last NAM block deliberately stays on normalization: calibrated
        // output at the chain's end would swing overall volume with each
        // capture's metadata (a cranked-amp model can sit 20+ dB hot). Net
        // effect: calibration governs drive/character, normalization governs
        // listening level. No clamp on the hand-off gain (it's a physical
        // level difference, not a guess), only a metadata sanity check that
        // falls back to normalization when the value is junk.
        // The smoother was prepared off the RT path (prepareChain / model
        // apply); here we only ever move its target.
        const float targetLufs = cacheTargetLoudness;  // use live target
        float blockGain = 1.0f;
        bool calibratedHandOff = false;
        if (cacheCalibrateInput && idx < lastNamIndex && block->namEngine->hasOutputLevel()) {
          const float modelOutputLevel = static_cast<float>(block->namEngine->getOutputLevel());
          if (std::isfinite(modelOutputLevel) && modelOutputLevel >= -60.0f &&
              modelOutputLevel <= 60.0f) {
            blockGain =
                juce::Decibels::decibelsToGain(modelOutputLevel - cacheInputCalibrationLevel);
            calibratedHandOff = true;
          }
        }
        if (!calibratedHandOff && block->normalizeEnabled) {
          float modelLoudnessDb = targetLufs;  // Default fallback
          if (block->namEngine->hasLoudness()) {
            modelLoudnessDb = static_cast<float>(block->namEngine->getLoudness());
          }
          // Junk metadata: leave the level alone. Nothing else limits the gain.
          if (!std::isfinite(modelLoudnessDb) || modelLoudnessDb < -100.0f || modelLoudnessDb > 0.0f) {
            modelLoudnessDb = targetLufs;
          }
          blockGain = juce::Decibels::decibelsToGain(targetLufs - modelLoudnessDb);
        }
        block->namNormalizationSmoother.setTargetValue(blockGain);

        // Apply per-block normalization / hand-off gain to the buffer
        auto* left = buffer.getWritePointer(0);
        auto* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        for (int i = 0; i < numSamples; ++i) {
          const float g = block->namNormalizationSmoother.getNextValue();
          left[i] *= g;
          if (right) right[i] *= g;
        }
      } catch (const std::exception&) {
        // RT-safe failure path: disable the block (stops it re-throwing every
        // block) and flag it; the message thread writes the log line when it
        // next serializes the chain; string building/logging can't run here.
        block->loaded = false;
        block->rtProcessingFailed.store(true);
        bumpChainRevision();  // wake the UI poll so the flag is drained
        buffer.copyFrom(0, 0, dryScratch, 0, 0, numSamples);
        if (numChannels > 1) {
          buffer.copyFrom(1, 0, dryScratch, 1, 0, numSamples);
        }
        continue;
      }
    } else if (block->type == ChainBlockType::IR && block->convolverMono != nullptr) {
      // IR Processing.
      try {
        // True-stereo only when: the IR file is stereo, the working buffer is stereo, and no
        // NAM block downstream would collapse the image back to mono. Otherwise apply the IR's
        // left channel to every audio channel (convolverMono, Stereo::no). Dual mono always
        // takes the mono path: each channel is its own mono chain, and inside a stereo-mode
        // lane (the definition of dual mono) a stereo IR convolves its left channel too.
        // getChainState reports the same rule per block (irImage).
        const bool noNamAfter = (idx > lastNamIndex);
        const bool useStereoIr = block->irNumChannels > 1 && numChannels > 1 && noNamAfter &&
                                 !rtDualMono && block->irStereoEnabled &&
                                 block->convolverStereo != nullptr;
        auto& convolver = useStereoIr ? *block->convolverStereo : *block->convolverMono;
        IrTail* const tail = (useStereoIr ? block->irTailStereo : block->irTailMono).get();
        const bool offline = isNonRealtime();

        // Convolution runs at the base rate inside the block's island: when
        // the chain is oversampled the island decimates the wet path, hands
        // the convolver base-rate frames, and interpolates back (a direct
        // pass at ×1). Linear processing gains nothing above the base rate;
        // this keeps IR CPU flat across oversampling factors and the IR
        // sound bit-identical to the non-oversampled chain.
        block->irBaseRateIsland.processBaseRateIsland(
            buffer.getArrayOfWritePointers(), numChannels, numSamples,
            [&convolver, tail, offline, numChannels](float* const* baseChannels, int baseFrames) {
              T3K_PROFILE_STAGE("IrConvolve");
              juce::dsp::AudioBlock<float> irBlock(baseChannels, static_cast<size_t>(numChannels),
                                                   static_cast<size_t>(baseFrames));
              processConvolverInChunks(convolver, irBlock, tail, offline);
            });

        // Unit-energy normalization, always on: an IR file's absolute level
        // is an accident of capture/export (unlike a NAM capture's, which is
        // real information, hence NAM's normalize toggle). Attenuation-only;
        // smoother is prepared in prepareChain / model apply, only the
        // target moves on the RT path.
        block->irNormalizationSmoother.setTargetValue(
            juce::jlimit(0.0f, 1.0f, block->irNormalizationGainLinear));
        for (int i = 0; i < numSamples; ++i) {
          const float g = block->irNormalizationSmoother.getNextValue();
          for (int ch = 0; ch < numChannels; ++ch) {
            buffer.getWritePointer(ch)[i] *= g;
          }
        }
      } catch (const std::exception& e) {
        DBG("Error in IR processing for block " << block->id << ": " << e.what());
      }
    }

    // EQ in the POST position (default): shapes the wet signal after the
    // model, before the dry/wet mix, so the dry share of Mix passes
    // untouched. Skipped entirely when flat/bypassed (the PRE position ran
    // before the model).
    if (!block->eq.isPre() && block->eq.isActive()) {
      block->eq.process(buffer);
    }

    // Per-block output stage: blend the wet signal with dry, then apply Out
    // Gain (centered at 0.5 == unity, ±24 dB) to the combined result. The
    // knob is the block's output fader, not a wet trim, so it has to move
    // the dry share of Mix too.
    //
    // Short (cab-like) IR blocks pad the wet term by a fixed -18 dB: cab
    // files are peak-normalized to 0 dBFS and spectrally concentrated, far
    // too hot at unity. The pad stays on the wet term, never the blend; at
    // mix < 100% the dry share passes at its natural level. Long
    // (reverb-like) IRs get no pad; unit-energy normalization already puts
    // them at ≈ dry level (see irIsLong in ChainBlock.h). The UI knob still
    // reads relative dB (0 at center); the pad is invisible chain gain
    // staging (see gainDb in ui/core/KnobScale.h). Classified at load, so pad
    // steps land while the engine-swap fade holds the wet term silent.
    const float irOffsetDb =
        (block->type == ChainBlockType::IR && !block->irIsLong) ? -18.0f : 0.0f;
    const float cabPadGain = juce::Decibels::decibelsToGain(irOffsetDb);
    const float gainDb = (block->outputGainNormalized - 0.5f) * 48.0f;
    block->outputGainSmoother.setTargetValue(juce::Decibels::decibelsToGain(gainDb));
    block->mixSmoother.setTargetValue(juce::jlimit(0.0f, 1.0f, block->mixNormalized));

    float blockOutputPeakL = 0.0f, blockOutputPeakR = 0.0f;
    for (int i = 0; i < numSamples; ++i) {
      // wetFadeGain rides the mix (bypass-bound glides crossfade toward
      // dry) and glides the post-mix Out Gain to unity in step, so a
      // completed fade lands exactly on the skipped block's pass-through.
      // swapWetMuteGain and the cab pad ride the wet term only, pre-mix
      // (engine swaps dip the wet path to silence without exposing the dry
      // input); see ChainBlock.h.
      const float wetGain = block->swapWetMuteGain.getNextValue() * cabPadGain;
      const float outGain = block->outputGainSmoother.getNextValue();
      const float fade = block->wetFadeGain.getNextValue();
      const float m = block->mixSmoother.getNextValue() * fade;
      const float postGain = 1.0f + (outGain - 1.0f) * fade;
      float wetL = buffer.getWritePointer(0)[i] * wetGain;
      float dryL = dryScratch.getReadPointer(0)[i];
      buffer.getWritePointer(0)[i] = (dryL * (1.0f - m) + wetL * m) * postGain;
      blockOutputPeakL = std::max(blockOutputPeakL, std::abs(buffer.getWritePointer(0)[i]));
      if (numChannels > 1) {
        float wetR = buffer.getWritePointer(1)[i] * wetGain;
        float dryR = dryScratch.getReadPointer(1)[i];
        buffer.getWritePointer(1)[i] = (dryR * (1.0f - m) + wetR * m) * postGain;
        blockOutputPeakR = std::max(blockOutputPeakR, std::abs(buffer.getWritePointer(1)[i]));
      }
    }

    // Fade handshake: tell a waiting requester the wet path is fully
    // silent and its change (swap/removal) can splice in silently. Which
    // gain carried the fade depends on the swap's shape (see ChainBlock.h).
    {
      const auto& fadeGain = muteSwap ? block->swapWetMuteGain : block->wetFadeGain;
      if (block->swapFadePending.load() && !fadeGain.isSmoothing() &&
          fadeGain.getCurrentValue() <= 0.001f)
        block->swapFadeDone.store(true);
    }

    // Block output meter: post EQ + mix + Out Gain, i.e. what this block
    // hands to the next one in the chain.
    const auto peakDb = [](float peak) {
      return peak > 0.0f ? std::max(-60.0f, juce::Decibels::gainToDecibels(peak)) : -60.0f;
    };
    // Finish the normal block crossfade before invalidating an echo. The
    // very next block may come with power on again, even at large buffers.
    if (block->effect && !wantsWet && !block->wetFadeGain.isSmoothing())
      block->effect->reset();

    block->outputMeterDbL.store(peakDb(blockOutputPeakL));
    block->outputMeterDbR.store(peakDb(numChannels > 1 ? blockOutputPeakR : blockOutputPeakL));

    // Feed the EQ editor's analyzer with the block's final output, only while
    // that block's EQ view is actually open in the UI. With two voices the
    // channels are different signals, so the analyzer keeps them apart and
    // shows the louder one per bin (see BlockSpectrum::pushSamples).
    if (block->spectrum.isEnabled())
      block->spectrum.pushSamples(buffer.getReadPointer(0),
                                  numChannels > 1 ? buffer.getReadPointer(1) : nullptr,
                                  numSamples, rtTwoVoices);
  }
  return stereoFx;
}

// The merge point's controls, from the cached parameters: the same ones
// the image stage reads for two unmerged chains. The Align deck sections
// are deliberately not passed (see MergeMixer.h).
MergeMixerParams TONE3000Processor::mergeMixerParams(bool stereoBus) const {
  return {.balance = cacheOutputBalance,
          .panLeft = cacheChainPanLeft,
          .panRight = cacheChainPanRight,
          .soloLeft = cacheChainSoloLeft,
          .soloRight = cacheChainSoloRight,
          .invertLeft = cacheChainInvertLeft,
          .invertRight = cacheChainInvertRight,
          .alignEnabled = cacheAlignEnabled,
          .alignOffset = cacheAlignOffset,
          .stereoBus = stereoBus};
}

int TONE3000Processor::lastNamIndex(const Lane& l) {
  for (int i = static_cast<int>(l.size()) - 1; i >= 0; --i) {
    const auto& block = l[static_cast<size_t>(i)];
    if (block->type == ChainBlockType::NAM && block->loaded && block->enabled)
      return i;
  }
  return -1;
}

bool TONE3000Processor::namFollows(ChainSide side) const {
  switch (side) {
    case ChainSide::Head:
      return laneHasNam(lane(ChainSide::Left)) ||
             (stereoEnabled.load() && laneHasNam(lane(ChainSide::Right))) || mergeTailHasNam();
    case ChainSide::Left:
    case ChainSide::Right:
      return mergeTailHasNam();
    case ChainSide::Tail:
      break;
  }
  return false;
}

void TONE3000Processor::prepareChainDomainBuffers() {
  // A chain-domain callback can carry more frames than the host block (a
  // 44.1k host upsampled to 48k, an oversampled chain).
  const int frames = juce::jmax(1, chainDomainBlockSize());
  for (auto& scratch : laneDryScratch) {
    scratch.setSize(2, frames, false, false, true);
    scratch.clear();
  }
  mergeMixer.prepare(chainSampleRate(), frames);
  mergeMixerSnapPending = true;
  mergeProbeTailScratch.setSize(2, frames, false, false, true);
}

// Fork/join for the two chains (see RtWorkerPool.h). The job contexts live
// on this stack frame and stay valid until forkJoin returns; the lambda
// decays to a plain function pointer, so forking allocates nothing on the RT
// path. Job 0 (Left) always runs on this thread; job 1 (Right) goes to a
// pool worker, or is stolen back inline when none picks it up.
void TONE3000Processor::processChainPair(juce::AudioBuffer<float>& leftBuffer,
                                         juce::AudioBuffer<float>& rightBuffer) {
  struct ChainJob {
    TONE3000Processor* proc;
    ChainSide side;
    juce::AudioBuffer<float>* buffer;
    void run() { proc->processLane(side, *buffer); }
  } jobs[2] = {{this, ChainSide::Left, &leftBuffer}, {this, ChainSide::Right, &rightBuffer}};

  if (rtParallelLanes) {
    void* ctxs[2] = {&jobs[0], &jobs[1]};
    rtWorkerPool.forkJoin([](void* ctx) { static_cast<ChainJob*>(ctx)->run(); }, ctxs, 2);
    return;
  }
  jobs[0].run();
  jobs[1].run();
}

// ##############################
// RT CHAIN STAGE (chain rate)
// ##############################
// The oversampled entry to the chain stage: the callable both invocation
// paths share (the boundary callback and the direct 48k-host path). Raises
// the rate by the current factor around processChainStage; transparent
// passthrough when oversampling is off. Called with chainMutex held.
void TONE3000Processor::processOversampledChainStage(float** inputs, float** outputs,
                                                     int numFrames) {
  chainOversampler.process(inputs, outputs, numFrames,
                           [this](float** chainIns, float** chainOuts, int chainFrames) {
                             processChainStage(chainIns, chainOuts, chainFrames);
                           });
}

// The encapsulated side of the chain-domain boundary: the lanes in signal
// order (see SharedLane in Processor.h) over the given channel pointers.
// Invoked at the chain rate (48 kHz × oversampling factor) via
// processOversampledChainStage. Called with chainMutex held (processBlock
// takes it). An empty lane is a no-op, so every topology is this sequence.
void TONE3000Processor::processChainStage(float** inputs, float** outputs, int numFrames) {
  // The boundary hands us distinct input/output buffers; the chain processes
  // in place, so move the audio to the output side first. On the direct path
  // the pointers alias and the copies are skipped.
  for (int ch = 0; ch < 2; ++ch) {
    if (outputs[ch] != inputs[ch])
      std::memcpy(outputs[ch], inputs[ch], sizeof(float) * static_cast<size_t>(numFrames));
  }

  // Mono mode: the Left path through the rig, Head → Left → Tail, as one
  // chain on the whole buffer.
  if (!rtStereoChains) {
    juce::AudioBuffer<float> chainBuffer(outputs, rtChainChannels, numFrames);
    bool stereoFx = false;
    for (const ChainSide side : {ChainSide::Head, ChainSide::Left, ChainSide::Tail})
      stereoFx = processLane(side, chainBuffer, stereoFx);
    rtStereoFx = stereoFx;
    mergeMixerSnapPending = true;
    return;
  }

  // Stereo mode: each channel carries one chain, processed in place.
  float* leftPtr[] = {outputs[0]};
  float* rightPtr[] = {outputs[1]};
  juce::AudioBuffer<float> leftBuf(leftPtr, 1, numFrames);
  juce::AudioBuffer<float> rightBuf(rightPtr, 1, numFrames);

  // Head: the shared blocks run once, on one channel, and their output
  // feeds both chains. A branched stereo rig has a mono source
  // (branchNeedsMonoInput), so both input channels carry it and channel 0
  // is it.
  if (chainBranch.active) {
    processLane(ChainSide::Head, leftBuf);
    std::memcpy(outputs[1], outputs[0], sizeof(float) * static_cast<size_t>(numFrames));
  }

  // The two chains are independent and can fork.
  processChainPair(leftBuf, rightBuf);
  if (!chainMerge.active) {
    mergeMixerSnapPending = true;
    return;
  }

  // Merge: mix the chains onto the bus (MergeMixer), then the tail lane
  // runs on it like a mono chain past its last NAM: two channels wide on a
  // stereo buffer, IRs per channel or in true stereo. The bus is stereo
  // unless a NAM in the tail or the rig makes what follows mono; then the
  // mixer sums the chains, so the NAM hears both rather than channel 0.
  if (rtMergeProbeBypass) {
    // Auto-align probe in flight (output muted): the two chain signals stay
    // on the output channels for the capture tap, and the tail runs on
    // silence so it rings out instead of ingesting the sweep.
    jassert(numFrames <= mergeProbeTailScratch.getNumSamples());
    mergeProbeTailScratch.clear(0, numFrames);
    float* silent[2] = {mergeProbeTailScratch.getWritePointer(0),
                        mergeProbeTailScratch.getWritePointer(1)};
    juce::AudioBuffer<float> tailBuf(silent, rtChainChannels, numFrames);
    processLane(ChainSide::Tail, tailBuf);
    mergeMixerSnapPending = true;
    return;
  }

  // Auto balance listens to the two chains here, the last point where they
  // are still separate (see runAutoBalanceStage).
  if (autoBalanceState.load(std::memory_order_acquire) ==
      static_cast<int>(AutoBalanceState::Listening))
    runAutoBalanceStage(outputs[0], outputs[1], numFrames, chainSampleRate());

  const auto params = mergeMixerParams(rtStereoRig && !mergeTailHasNam());
  if (mergeMixerSnapPending) {
    mergeMixer.snapTo(params);
    mergeMixerSnapPending = false;
  }
  mergeMixer.process(outputs[0], outputs[1], numFrames, params);

  juce::AudioBuffer<float> tailBuf(outputs, rtChainChannels, numFrames);
  processLane(ChainSide::Tail, tailBuf);
}

// The image matrix's targets for a bus image. Balance trims the two things
// on the bus against each other: the two chains, Spread's two sides, or the
// two voices (a diagonal L/R tilt for the last two: pan inactive). It is
// forced center where there is nothing to trim (a plain mono bus, or a
// merged rig, balanced at the merge). Pan, solo and polarity belong to two
// unmixed chains; on a rig that can't reproduce stereo those fold to mono.
ImageGains TONE3000Processor::imageStageGains(BusImage image, bool stereoRig) const noexcept {
  const bool twoChains = image == BusImage::TwoChains;
  const bool monoFold = twoChains && !stereoRig;
  const bool applyBalance = image != BusImage::Mono && image != BusImage::Merged;
  return imageMatrixGains(twoChains && !monoFold, monoFold,
                          applyBalance ? cacheOutputBalance : 0.5f,
                          cacheChainPanLeft, cacheChainPanRight,
                          twoChains && cacheChainSoloLeft, twoChains && cacheChainSoloRight,
                          twoChains && cacheChainInvertLeft, twoChains && cacheChainInvertRight);
}

// ##############################
// POST-CHAIN STEREO IMAGE (host rate)
// ##############################
// Runs right after each chain-stage slice, before the downstream stages
// (DC / tone stack / output gain + meters) so they see the real image.
// Order matters: the mode's image engine runs first so it always shapes
// full chain output, then the balance/pan matrix mixes the result.
//  - Mono chain mode: the Spread builds the stereo image from the channel-0
//    chain output (an ADT-style double, see Spread.h), unless it is placed
//    before the chain (setSpreadPre): then it ran ahead of the chain stage
//    and this stage only meters and balances its two voices. Engage/bypass is its
//    internal ~25 ms crossfade against the untouched buffer; fully skipped
//    once idle. It needs a rig that can reproduce the double (`stereoRig`);
//    otherwise it stays idle no matter what its parameter says, so a preset
//    arriving with spread on plays as the plain mono chain (the UI greys
//    the group out).
//  - Stereo chain mode: Align delays one chain in place via StereoOffset,
//    corrective by default (see StereoOffset.h): 0 ms = identity, all
//    transitions glide through identity; fully skipped once idle. It runs
//    on any rig: on a mono rig it shapes the sum below (aligning two chains
//    matters most when they are about to be summed).
//  - The opposite mode's engine is force-idled (no fade needed): mode
//    switches always ride the chain-edit fade, so the hard stop lands on
//    silence.
//  - Balance + pan (one 2×2 matrix, see imageMatrixGains): the balance trim
//    scales each *chain*, then the constant-power pan blend mixes them
//    across the output bus. The centered/hard-panned default is the
//    identity and skips the loop. On a mono rig with stereo chains the same
//    matrix becomes the mono fold, ½(balL·L + balR·R) onto both channel
//    pointers; solo and polarity keep working inside the sum, the pans are
//    inert. Balance is forced center whenever it can't do anything (mono
//    chain with neither a running spread nor dual mono), so a leftover Bal
//    setting can't skew a plain mono bus, matching the UI hiding the knob.
void TONE3000Processor::processImageStage(float* chL, float* chR, int numFrames,
                                          bool stereoRig) {
  // Allocation-free stereo view over the two chain channels, for the
  // engines' AudioBuffer interfaces.
  float* imageChannels[2] = {chL, chR};
  juce::AudioBuffer<float> image(imageChannels, 2, numFrames);

  // Spread builds a stereo double from channel 0; in dual mono the chain
  // already outputs two real channels, so it stays idle (the parameter keeps
  // its value and the UI dims the group, as on a mono rig).
  // A merged rig reaches this stage already mixed: Align, balance, pan, solo
  // and polarity acted at the merge (MergeMixer), so none of the two-chain
  // work below applies to it, and Spread, a mono chain feature, stays idle
  // for it like for any stereo-mode rig.
  // Placed before the chain, Spread already ran (processBlock) and what
  // arrives here is its two voices.
  const BusImage busImage = resolveBusImage(rtStereoChains, chainMerge.active, rtTwoVoices,
                                            cacheSpreadEnabled && stereoRig && !rtSpreadPre);
  const bool merged = busImage == BusImage::Merged;
  const bool twoChains = busImage == BusImage::TwoChains;
  const bool spreadActive = busImage == BusImage::Spread;
  const bool monoFold = twoChains && !stereoRig;

  if (twoChains) {
    spread.forceIdle();

    // Auto-align probe capture: the raw chain outputs BEFORE the align
    // delay and the image matrix's polarity flips, so the measurement is
    // the chains' absolute misalignment and relative polarity, independent
    // of the current corrections (a second run measures the total, not the
    // residual). Zero work unless a probe is running.
    autoOffset.captureChainOutputs(chL, chR, numFrames);

    stereoOffset.setTarget(
        StereoOffsetParams::fromNormalized(cacheAlignOffset, cacheAlignWobble,
                                           cacheAlignCrossover, cacheAlignWobbleEnabled,
                                           cacheAlignCrossoverEnabled, cacheAlignDiffuseEnabled),
        cacheAlignEnabled);
    if (stereoOffset.isRunning())
      stereoOffset.process(image);
  } else if (merged) {
    stereoOffset.forceIdle();
    spread.forceIdle();
    // While the probe runs the chain stage hands over the two unsummed
    // lanes (rtMergeProbeBypass), so the capture reads what it reads above.
    autoOffset.captureChainOutputs(chL, chR, numFrames);
  } else {
    stereoOffset.forceIdle();
    if (!rtSpreadPre) {
      spread.setTarget(spreadParams(), spreadActive);
      if (spread.isRunning())
        spread.process(image, rtStereoFx);
    }
  }

  // Spread's mono-safety meter, on what the chain stage and Spread leave on
  // the bus. Still running after process() = audible this block; once the
  // bypass fade lands (or the mode's hard stop) the meter rests at 1.
  if (spread.isRunning()) {
    float sumLR = 0.0f, sumLL = 0.0f, sumRR = 0.0f;
    for (int i = 0; i < numFrames; ++i) {
      sumLR += chL[i] * chR[i];
      sumLL += chL[i] * chL[i];
      sumRR += chR[i] * chR[i];
    }
    spreadCorrelation.update(sumLR, sumLL, sumRR, numFrames);
    spreadCorrelationLive = true;
  } else if (spreadCorrelationLive) {
    spreadCorrelation.reset();
    spreadCorrelationLive = false;
  }

  // Auto balance listening tap: the raw chain outputs, before the balance
  // and pan gains, so the measurement is the chains' true mismatch. It must
  // sit pre-pan: post-pan the two channels converge as the pans approach
  // center even when the chains are badly mismatched, which would starve
  // the measurement. Zero work unless armed.
  // A merged rig is tapped at the merge point instead (processChainStage).
  if (!merged && autoBalanceState.load(std::memory_order_acquire) ==
                     static_cast<int>(AutoBalanceState::Listening))
    runAutoBalanceStage(chL, chR, numFrames, hostSampleRate);

  // The matrix has work only when two real output channels exist, or when
  // folding stereo chains onto a mono rig (mono chain mode there needs no
  // matrix: channel 0 already is the output). Solo and polarity key on the
  // chain mode, not the rig: two chains are worth auditioning and
  // re-polarizing inside the sum too. All four gains are smoothed so knob
  // moves AND the solo/invert/fold gating glide instead of stepping (pop).
  if (stereoRig || monoFold) {
    const auto g = imageStageGains(busImage, stereoRig);
    imageGainLtoL.setTargetValue(g.lToL);
    imageGainLtoR.setTargetValue(g.lToR);
    imageGainRtoL.setTargetValue(g.rToL);
    imageGainRtoR.setTargetValue(g.rToR);

    const bool smoothing = imageGainLtoL.isSmoothing() || imageGainLtoR.isSmoothing() ||
                           imageGainRtoL.isSmoothing() || imageGainRtoR.isSmoothing();
    const bool identity = std::abs(g.lToL - 1.0f) < 1.0e-4f &&
                          std::abs(g.rToR - 1.0f) < 1.0e-4f && std::abs(g.lToR) < 1.0e-4f &&
                          std::abs(g.rToL) < 1.0e-4f;
    if (smoothing || !identity) {
      for (int i = 0; i < numFrames; ++i) {
        const float ll = imageGainLtoL.getNextValue();
        const float lr = imageGainLtoR.getNextValue();
        const float rl = imageGainRtoL.getNextValue();
        const float rr = imageGainRtoR.getNextValue();
        const float chainL = chL[i];
        const float chainR = chR[i];
        chL[i] = chainL * ll + chainR * rl;
        chR[i] = chainL * lr + chainR * rr;
      }
    }
  }
}

// ################
// RT PROCESS BLOCK
// ################
void TONE3000Processor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
  juce::ScopedNoDenormals noDenormals;
  // Times this whole callback against its real-time budget (the CPU readout).
  juce::AudioProcessLoadMeasurer::ScopedTimer loadTimer(loadMeasurer, buffer.getNumSamples());
  T3K_PROFILE_BLOCK(buffer.getNumSamples(), hostSampleRate);

  // Mapped MIDI first, so parameter moves (bypass stomps, expression sweeps)
  // land before this block's cached-parameter refresh below.
  midiMapper.processMidi(midi);
  const auto applyPitchPedals = [&](bool stereo) {
    // Performance gestures never create undo entries. Resolve the same
    // positional target as Block Power, including the shared head and tail.
    for (const auto& move : midiMapper.takePitchPedalMoves()) {
      if (move.rightLane && !stereo)
        continue;
      auto* block = blockAtPosition(move.blockIndex, move.rightLane);
      if (block && block->type == ChainBlockType::WHAMMY && block->effectParams.fxPedal != move.value) {
        block->effectParams.fxPedal = move.value;
        pitchPedalChanged.store(true, std::memory_order_relaxed);
      }
    }
  };

  const int numSamples = buffer.getNumSamples();
  const int numChannels = buffer.getNumChannels();

  if (numSamples <= 0 || numChannels <= 0) {
    // A stopped host can send controller events without audio. Commit now
    // so a later manual edit wins. On contention the mapper retains the move.
    juce::ScopedTryLock lock(chainMutex);
    if (lock.isLocked())
      applyPitchPedals(stereoEnabled.load());
    buffer.clear();
    outputMeterLevelL.store(-60.0f);
    outputMeterLevelR.store(-60.0f);
    return;
  }

  updateCachedParameters();

  // Heartbeat for isAudioActive(): fade handshakes skip their bounded waits
  // when no callbacks are running (nothing is audible then).
  lastAudioCallbackMs.store(juce::Time::currentTimeMillis());

  // Input fold-down, up front so everything downstream (meters, tuner,
  // chains) sees the effective source:
  // - Mono input device (standalone): signal only arrives on channel 0,
  //   so mirror it.
  // - Input mode L/R on a stereo source: duplicate the chosen channel onto
  //   both, exactly like a host feeding a mono source to a stereo bus.
  // - Stereo on a mono chain: sum to mono, ½(L+R), the host's own fold law
  //   (a mono source on a stereo track, L == R, passes bit-identically; a
  //   real stereo source reaches the chain whole instead of left-only).
  //   Dual Mono folds the same way whenever it can't engage (mono rig; see
  //   dualMonoEngaged), so the two modes only differ when both takes can
  //   actually be processed and heard. With stereo chains neither folds:
  //   channel 0 feeds the Left chain and channel 1 the Right.
  // Dual mono is resolved once per callback, here, so the fold and the chain
  // stage below always agree on it (a mode change landing between the two
  // reads could otherwise fold the input and then run two voices on it).
  rtDualMono = numChannels > 1 && dualMonoEngaged();
  if (numChannels > 1) {
    if (standaloneMonoInput.load()) {
      buffer.copyFrom(1, 0, buffer, 0, 0, numSamples);
    } else {
      const auto mode = static_cast<InputMode>(inputMode.load());
      const bool sumToMono =
          !stereoEnabled.load() &&
          (mode == InputMode::Stereo || (mode == InputMode::DualMono && !rtDualMono));
      switch (mode) {
        case InputMode::Left: buffer.copyFrom(1, 0, buffer, 0, 0, numSamples); break;
        case InputMode::Right: buffer.copyFrom(0, 0, buffer, 1, 0, numSamples); break;
        case InputMode::Stereo:
        case InputMode::DualMono:
          if (sumToMono) {
            buffer.applyGain(0, 0, numSamples, 0.5f);
            buffer.addFrom(0, 0, buffer, 1, 0, numSamples, 0.5f);
            buffer.copyFrom(1, 0, buffer, 0, 0, numSamples);
          }
          break;
      }
    }
  }

  // #########################
  // Input gain + noise gate
  // #########################

  // Input gain (level ±24 dB), constant across the block. Computed up front
  // so the meters can show the post-gain level without a second pass over
  // the samples.
  const float inputGain = mainStageGain(cacheInputLevel);

  // Per-channel input meters: raw peaks scaled by the input gain, so the
  // meter tracks the knob. Pre-gate on purpose: a closed gate would
  // otherwise read as a dead input. Mono sources report the same level on
  // both channels.
  auto peakToDb = [](float peak) {
    return peak > 0.0f ? std::max(-60.0f, juce::Decibels::gainToDecibels(peak)) : -60.0f;
  };
  {
    float peakL = 0.0f, peakR = 0.0f;
    const auto* l = buffer.getReadPointer(0);
    for (int i = 0; i < numSamples; ++i)
      peakL = std::max(peakL, std::abs(l[i]));
    if (numChannels > 1) {
      const auto* r = buffer.getReadPointer(1);
      for (int i = 0; i < numSamples; ++i)
        peakR = std::max(peakR, std::abs(r[i]));
    } else {
      peakR = peakL;
    }
    inputMeterLevelL.store(peakToDb(peakL * inputGain));
    inputMeterLevelR.store(peakToDb(peakR * inputGain));
  }

  // Feed the tuner from the raw input (pre-gain, pre-gate) while the tuner
  // screen is open. Channel 0 only: guitar sources are mono, and mixing
  // channels risks phase cancellation.
  if (tuner.isEnabled())
    tuner.pushSamples(buffer.getReadPointer(0), numSamples);

  // Apply the input gain (vectorized).
  for (int ch = 0; ch < numChannels; ++ch)
    buffer.applyGain(ch, 0, numSamples, inputGain);

  // Noise gate, post input gain so the threshold knob's dB meaning matches
  // the level heading into the chain. Envelope/hysteresis gate (NoiseGate.h);
  // re-enabling resets the detector so a stale envelope never gates the
  // first block.
  if (cacheGateEnabled) {
    T3K_PROFILE_STAGE("Gate");
    if (!gateWasEnabled)
      inputGate.reset();
    inputGate.setParams({cacheGateThreshold, cacheGateRelease, cacheGateHold, cacheGateRange});
    inputGate.process(buffer);
  }
  gateWasEnabled = cacheGateEnabled;

  // Even at zero Mix the powered pitch shifter delays the dry signal.
  // Clear it before the first post-reset input can reach a fresh delay.
  const bool transport = resetTransport.load() && resetTransport.exchange(false);
  if (transport)
    pitchShift.reset();

  // Pitch shift (PitchShift.h): shifts the instrument before the chain, so
  // the amp sees a down-tuned (or whammy-bent) guitar. After the gate so it
  // decides on the real transients; before the auto-align probe below,
  // whose sweep must never be shifted. Runs while powered and through the
  // power-off blend; once that lands it is a bit-exact, zero-latency
  // passthrough. The latency report rides the power parameter
  // (updateLatency), not this path.
  pitchShift.setEnabled(cachePitchEnabled);
  if (pitchShift.isRunning()) {
    T3K_PROFILE_STAGE("PitchShift");
    pitchShift.setParams(cachePitch);
    pitchShift.process(buffer);
  }

  // #########################
  // Auto-align probe injection (see AutoOffset.h): while a measurement is
  // running, both chains eat the pre-generated sweep instead of the
  // instrument. Injected downstream of the whole input stage, so the meters
  // and gate keep tracking the live signal but none of it reaches the
  // measurement; the output is muted for the duration (the probe mute stage
  // below). Stereo chain mode only (any rig: on a mono buffer the scratch
  // mirror in the chain-stage loop feeds the probe to the Right lane);
  // losing the mode mid-run cancels (the atomic flip is audio-thread safe).
  // #########################
  const auto alignment = autoOffset.state();
  if (alignment != AutoOffset::State::Idle && !stereoEnabled.load())
    autoOffset.cancel();
  rtMergeProbeBypass = autoOffset.renderProbeInput(buffer.getWritePointer(0), numSamples);
  if (rtMergeProbeBypass && numChannels > 1)
    buffer.copyFrom(1, 0, buffer, 0, 0, numSamples);

  // ####################
  // Auto-align measures the direct rig. Never feed a measurement sweep,
  // muted tuning note or partially spliced rig back into the delay lines.
  const bool measuring = rtMergeProbeBypass || alignment == AutoOffset::State::Captured ||
                         alignment == AutoOffset::State::Analyzing;
  const bool muteTuner = tunerMuteActive();
  const bool wasMuted = outputGainSmoother.getCurrentValue() == 0.0f;
  const bool splicing = chainEditFadePending.load() && chainEditFadeDone.load();
  rtSkipEffects = measuring;
  if (wasMuted || measuring || splicing)
    ++rtEffectGeneration;

  // MODULAR CHAIN PROCESSING (chain domain: 48 kHz × OS factor, see ChainDomain.h)
  // ####################
  // Runs under chainMutex, but the render thread must never *block* behind a
  // long splice. Preset/undo restores hold chainMutex on the message thread
  // while they decode megabytes of embedded model bytes; a blocking lock here
  // stalls the CoreAudio render thread for 100+ ms, which overloads the
  // driver and can restart the device (observed in the field: repeated
  // prepareToPlay/releaseResources cycles and a fallback to the OS default
  // device right after heavy preset loads). So: try the lock first. If it's
  // contended while the chain-edit fade has fully landed (pending && done ⇒
  // the tap below outputs silence no matter what the chain produces), skip
  // the stage wait-free: inaudible, and the splice can take as long as it
  // needs. Contention outside a landed fade is ordinary and brief (UI state
  // pulls, engine installs), so fall back to the blocking lock.

  // The rig can reproduce a stereo image: two buffer channels AND a detected
  // stereo output (a standalone mono output device still hands us a stereo
  // buffer but plays only channel 0). Gates Spread, and flips the image
  // matrix into the mono fold for stereo chains (see processImageStage).
  const bool stereoRig =
      numChannels >= 2 && stereoOutputDetected.load(std::memory_order_relaxed);

  const auto runChainStage = [&] {
    const bool edited = resetEffects.load() && resetEffects.exchange(false);
    if (transport) {
      chainOversampler.reset();
      for (const auto& blocks : lanes)
        for (const auto& block : blocks)
          if (block->type == ChainBlockType::IR) {
            block->irBaseRateIsland.reset();
            block->resetIr();
          }
      // With the exact prepared dimensions Reset only clears buffers.
      if (chainBoundary)
        chainBoundary->Reset(hostSampleRate, chainBoundaryCapacity);
    }
    if (transport || edited)
      ++rtEffectGeneration;

    // Stereo chains follow the mode alone: on a mono rig both lanes still
    // run (the Right lane on the scratch channel) and the image stage sums
    // them, so a two-chain rig is heard in full instead of half.
    rtStereoChains = stereoEnabled.load();
    // Read host tempo once, before dispatching either lane. A missing
    // tempo selects the saved BPM of each synchronised block.
    rtHostBpm = 0;
    if (needsEffectTempo)
      if (auto* playHead = getPlayHead())
        if (const auto pos = playHead->getPosition())
          rtHostBpm = pos->getBpm().orFallback(0.0);

    applyPitchPedals(rtStereoChains);
    rtChainChannels = juce::jmin(numChannels, 2);
    rtStereoRig = stereoRig;
    // rtDualMono was resolved up front, with the input fold.

    // Spread before the chain (see setSpreadPre). The input stage left the
    // same signal on both channels; Spread turns it into the dry and the
    // lagged take, and the chain below runs one voice on each. It engages
    // only once the second voice is awake (resolvePreVoices). A placement
    // flip hands the engine from one stage to the other, on a muted chain.
    const bool spreadPreNow = stereoRig && !rtDualMono && !rtStereoChains && isSpreadPre();
    if (spreadPreNow != rtSpreadPre)
      spread.forceIdle();
    rtSpreadPre = spreadPreNow;
    resolvePreVoices();
    if (rtSpreadPre) {
      spread.setTarget(spreadParams(), cacheSpreadEnabled && preVoices == PreVoices::Awake);
      if (spread.isRunning())
        spread.process(buffer);
    }

    // One multi-core resolution per callback (under chainMutex): the phase
    // fork only needs the setting and live workers, while the lane fork
    // additionally needs stereo chains where both sides of the parallel
    // section carry work (otherwise the handoff costs more than the empty
    // loop it would hide).
    const bool multiCore =
        multiCoreEnabled.load(std::memory_order_relaxed) && rtWorkerPool.isRunning();
    rtPhasePool = multiCore ? &rtWorkerPool : nullptr;
    rtParallelLanes = false;
    if (rtStereoChains && multiCore)
      rtParallelLanes =
          laneHasWork(lane(ChainSide::Left)) && laneHasWork(lane(ChainSide::Right));

    // Hosts occasionally exceed the block size they promised in prepareToPlay.
    // Feed the chain stage in prepared-size slices so the boundary's internal
    // buffers (and the chain-domain scratch) can never overflow; a single
    // pass in the normal case.
    const int maxSlice = juce::jmax(1, maxBlockSize);
    for (int offset = 0; offset < numSamples; offset += maxSlice) {
      const int sliceLen = juce::jmin(maxSlice, numSamples - offset);

      // The boundary is a fixed 2-channel container, so a mono host buffer
      // gets the scratch as its second channel: silent in mono chain mode,
      // the Right lane's working channel with stereo chains (mirrored input
      // in, lane output out, consumed by the fold below).
      float* channels[2] = {buffer.getWritePointer(0) + offset,
                            numChannels > 1 ? buffer.getWritePointer(1) + offset
                                            : chainScratchChannel.getWritePointer(0)};
      if (numChannels == 1 && rtStereoChains)
        std::memcpy(channels[1], channels[0], sizeof(float) * static_cast<size_t>(sliceLen));

      if (chainBoundary != nullptr) {
        T3K_PROFILE_STAGE("Resample");
        chainBoundary->ProcessBlock(channels, channels, sliceLen, chainStageFunc);
      } else
        processOversampledChainStage(channels, channels, sliceLen);

      // Image stage per slice: on a mono host buffer the scratch channel
      // only holds the Right lane's output for this slice, so it must be
      // folded before the next slice reuses it.
      processImageStage(channels[0], channels[1], sliceLen, stereoRig);
    }
    advancePreVoices(numSamples);
  };

  {
    juce::ScopedTryLock tryLock(chainMutex);
    if (tryLock.isLocked()) {
      runChainStage();
    } else if (chainEditFadePending.load() && chainEditFadeDone.load()) {
      // The skipped chain still needs its transport reset on the next render.
      if (transport)
        resetTransport.store(true);
      // A splice owns the lock and the output is held at silence: hand the
      // downstream stages a cleared buffer instead of raw input (the tap
      // would zero it anyway, but the DC blocker sits before the tap).
      buffer.clear();
    } else {
      juce::ScopedLock lock(chainMutex);
      runChainStage();
    }
  }

  // Invalidate audio accumulated under a held splice even when the
  // loader releases the hold before the next callback.
  if (splicing)
    ++rtEffectGeneration;

  // ##########
  // DC blocker
  // ##########
  {
    // ProcessorDuplicator runs an independent filter instance per channel, so a
    // single duplicator covers the whole (mono or stereo) buffer. Running a
    // second one here would high-pass every channel twice.
    juce::dsp::AudioBlock<float> block(buffer);
    juce::dsp::ProcessContextReplacing<float> context(block);
    dcBlocker.process(context);
  }

  // ##########
  // Chain-edit fade (see ChainEditFade): structural edits that can't be
  // expressed as one block's wet fade (reorder, cross-lane move, preset /
  // undo restores) glide the whole chain output to silence, splice the edit
  // in between callbacks, and glide back. Idle cost: one atomic load + one
  // branch.
  //
  // The tap deliberately sits AFTER the image stage and DC blocker:
  //  - Image stage: its hard stops on mode switches (forceIdle) land
  //    upstream of this gain, so they still splice into silence.
  //  - DC blocker: NAM models can idle at a DC offset, and a restored rig's
  //    blocks fade in while the chain is held muted. With the tap upstream
  //    of the blocker, the blocker would settle to zero state during the
  //    hold and the new rig's DC would step through it at release, an
  //    audible thump on every preset/undo switch. Downstream of the
  //    blocker, the blocker tracks the live chain (including its DC)
  //    throughout the hold, so release ramps in an already-centered signal.
  // ##########
  {
    const bool editPending = splicing || chainEditFadePending.load();
    const float fadeTarget = editPending ? 0.0f : 1.0f;
    if (fadeTarget != chainEditFadeGain.getTargetValue()) {
      // The fade changes direction: take this session's ramp length (see
      // ChainEditFade). reset() snaps the smoother to its target, so the
      // current gain is carried across it.
      const float current = chainEditFadeGain.getCurrentValue();
      chainEditFadeGain.reset(getSampleRate(), chainEditFadeSeconds.load());
      chainEditFadeGain.setCurrentAndTargetValue(current);
    }
    chainEditFadeGain.setTargetValue(fadeTarget);
    if (chainEditFadeGain.isSmoothing()) {
      for (int i = 0; i < numSamples; ++i) {
        const float g = chainEditFadeGain.getNextValue();
        for (int ch = 0; ch < numChannels; ++ch)
          buffer.getWritePointer(ch)[i] *= g;
      }
      // The ramp landed on silence inside this buffer and the rest of it is
      // already zeroed, so the splice can go in before the next callback.
      if (editPending && !chainEditFadeGain.isSmoothing())
        chainEditFadeDone.store(true);
    } else if (editPending && chainEditFadeGain.getCurrentValue() <= 0.001f) {
      // Fully faded: hold silence until the editor thread finishes its splice.
      buffer.clear();
      chainEditFadeDone.store(true);
    }
  }

  // ##########
  // EQ section (global 3-band tone stack), post-chain.
  // ##########
  processToneStack(buffer);

  // ##########
  // Auto-align probe mute: fades the output before the probe starts, holds
  // silence through capture and analysis, ramps back after the result is
  // applied (see AutoOffset.h). Sits before the output stage so the meters
  // show the mute honestly. Idle cost: one atomic load.
  // ##########
  // Cancel/resume may arrive between rendering and output of a probe.
  if (measuring)
    buffer.clear();
  else
    autoOffset.applyOutputGain(buffer);

  // ###########
  // Output gain (level ±24 dB, same on both channels; the balance trim
  // lives in the post-chain image matrix above, pre-pan). Smoothed so knob
  // moves glide instead of stepping once per block. Per-channel output
  // meters ride the same pass.
  // ###########
  {
    // The tuner mute rides the same glide: only honoured while the tuner is open.
    outputGainSmoother.setTargetValue(muteTuner ? 0.0f : mainStageGain(cacheOutputLevel));

    float peakL = 0.0f, peakR = 0.0f;
    auto* l = buffer.getWritePointer(0);
    auto* r = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;
    for (int i = 0; i < numSamples; ++i) {
      const float g = outputGainSmoother.getNextValue();
      l[i] *= g;
      peakL = std::max(peakL, std::abs(l[i]));
      if (r) {
        r[i] *= g;
        peakR = std::max(peakR, std::abs(r[i]));
      }
    }
    if (numChannels < 2) 
      peakR = peakL;
    outputMeterLevelL.store(peakToDb(peakL));
    outputMeterLevelR.store(peakToDb(peakR));
  }
}

// ##################
// ENABLE EDITOR / UI
// ##################
bool TONE3000Processor::hasEditor() const {
  return true;
}

// ##############
// CREATE EDITOR
// ##############
juce::AudioProcessorEditor* TONE3000Processor::createEditor() {
#if !HEADLESS
  return new t3k::ui::NativeEditor(*this);
#else
  return nullptr;
#endif
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
  return new TONE3000Processor();
}

// #########################
// AUTO BALANCE (one-shot chain energy match)
// #########################
// The workflow is "click =, play for a couple of seconds, done": we measure
// the user's real playing rather than injecting a test signal, because NAM
// chains are nonlinear (a noise burst at an arbitrary level says little about
// how the chains compare under a real pick attack) and a burst would be
// audible at the output. Continuous AGC is deliberately avoided; it would
// chase the player's dynamics instead of correcting a static chain mismatch.
// The tap sits on the raw chain outputs, before the balance/pan matrix, so
// the measured mismatch (and the balance value it produces) is independent
// of the current pan positions.

namespace {
// Signal gate: blocks whose loudest channel is below this RMS don't count
// toward the measurement, so silence between phrases can't dilute it.
constexpr double kAutoBalanceFloorRms = 3.16e-3;  // -50 dBFS
constexpr double kAutoBalanceMeasureSeconds = 2.0;
constexpr double kAutoBalanceTimeoutSeconds = 15.0;
}  // namespace

void TONE3000Processor::startAutoBalance() {
  // Reset is safe from the message thread: the audio thread only touches the
  // accumulators while the state is Listening, and the release-store below
  // publishes the zeroed accumulators together with the state flip.
  autoBalanceSumL = 0.0;
  autoBalanceSumR = 0.0;
  autoBalanceSamples.store(0, std::memory_order_relaxed);
  autoBalanceElapsed.store(0, std::memory_order_relaxed);
  autoBalanceState.store(static_cast<int>(AutoBalanceState::Listening),
                         std::memory_order_release);
}

void TONE3000Processor::cancelAutoBalance() {
  autoBalanceState.store(static_cast<int>(AutoBalanceState::Idle), std::memory_order_release);
}

// Audio thread, on the two raw chain signals (pre-balance/pan, or pre-merge
// at the chain rate on a merged rig), only while Listening. `tapRate` is
// the sample rate of the signals handed in.
void TONE3000Processor::runAutoBalanceStage(const float* l, const float* r, int numSamples,
                                            double tapRate) {
  autoBalanceTapRate.store(tapRate, std::memory_order_relaxed);
  autoBalanceElapsed.fetch_add(numSamples, std::memory_order_relaxed);

  {
    double sumL = 0.0, sumR = 0.0;
    for (int i = 0; i < numSamples; ++i) {
      sumL += static_cast<double>(l[i]) * l[i];
      sumR += static_cast<double>(r[i]) * r[i];
    }

    const double blockRms = std::sqrt(std::max(sumL, sumR) / std::max(1, numSamples));
    if (blockRms > kAutoBalanceFloorRms) {
      autoBalanceSumL += sumL;
      autoBalanceSumR += sumR;
      autoBalanceSamples.fetch_add(numSamples, std::memory_order_relaxed);
    }
  }

  const auto needed = static_cast<juce::int64>(kAutoBalanceMeasureSeconds * tapRate);
  if (autoBalanceSamples.load(std::memory_order_relaxed) >= needed) {
    const double energyL = std::max(autoBalanceSumL, 1.0e-12);
    const double energyR = std::max(autoBalanceSumR, 1.0e-12);
    // Positive = left chain louder. The balance trim corrects up to ±12 dB
    // per chain (±24 dB relative), so clamp to what the knob can express.
    autoBalanceMatchedDb = static_cast<float>(
        juce::jlimit(-24.0, 24.0, 10.0 * std::log10(energyL / energyR)));
    autoBalanceState.store(static_cast<int>(AutoBalanceState::Measured),
                           std::memory_order_release);
  } else if (autoBalanceElapsed.load(std::memory_order_relaxed) >
             static_cast<juce::int64>(kAutoBalanceTimeoutSeconds * tapRate)) {
    autoBalanceState.store(static_cast<int>(AutoBalanceState::TimedOut),
                           std::memory_order_release);
  }
}

// Message thread (UI poll). Applying the result here, not on the audio
// thread, keeps setValueNotifyingHost off the RT path and on the thread
// hosts expect parameter gestures from.
juce::var TONE3000Processor::pollAutoBalance() {
  juce::DynamicObject::Ptr obj = new juce::DynamicObject();
  const auto state =
      static_cast<AutoBalanceState>(autoBalanceState.load(std::memory_order_acquire));

  switch (state) {
    case AutoBalanceState::Listening: {
      const auto needed = static_cast<juce::int64>(
          kAutoBalanceMeasureSeconds * autoBalanceTapRate.load(std::memory_order_relaxed));
      const auto samples = autoBalanceSamples.load(std::memory_order_relaxed);
      obj->setProperty("state", "listening");
      obj->setProperty("progress",
                       juce::jlimit(0.0, 1.0, static_cast<double>(samples) /
                                                  static_cast<double>(std::max<juce::int64>(1, needed))));
      break;
    }
    case AutoBalanceState::Measured: {
      // diff dB → knob position: the trim applies ∓diff/2 to the Left chain
      // and ±diff/2 to the Right, and the knob maps (value - 0.5) · 24 to
      // the per-chain trim dB (see balanceChainGain).
      const float diffDb = autoBalanceMatchedDb;
      const float balance = juce::jlimit(0.0f, 1.0f, 0.5f + diffDb / 48.0f);
      if (auto* param = parameters.getParameter("outputBalance")) {
        param->beginChangeGesture();
        param->setValueNotifyingHost(balance);
        param->endChangeGesture();
      }
      autoBalanceState.store(static_cast<int>(AutoBalanceState::Idle),
                             std::memory_order_release);
      obj->setProperty("state", "done");
      obj->setProperty("matchedDb", diffDb);
      juce::Logger::writeToLog("[AutoBalance] Matched L/R (diff " +
                               juce::String(diffDb, 2) + " dB)");
      break;
    }
    case AutoBalanceState::TimedOut:
      autoBalanceState.store(static_cast<int>(AutoBalanceState::Idle),
                             std::memory_order_release);
      obj->setProperty("state", "timeout");
      break;
    case AutoBalanceState::Idle:
      obj->setProperty("state", "idle");
      break;
  }
  return juce::var(obj.get());
}

// #########################
// AUTO ALIGN (probe-based chain time alignment, stereo chain mode)
// #########################
// One [=] press runs a deterministic internal sweep through both chains
// with the output muted for under half a second; the whole measurement
// (probe schedule, capture, GCC-PHAT estimation) lives in AutoOffset
// (AutoOffset.h). The processor's share is the probe injection / capture
// tap / mute stage in processBlock, and applying the result to the host
// parameters here on the message thread.

namespace {
// Rejection gate: peak sharpness is the PHAT-native quality metric and sits
// far above this on every healthy run (5+ measured across real NAM/IR rig
// pairs; junk in-window peaks land near 1), so a failure means the capture
// was disturbed (a chain edit spliced mid-probe, a silently broken chain)
// or the true misalignment is beyond the ±24 ms the knob can express.
// Reject and log instead of setting a junk offset. The raw-waveform
// confidence is deliberately NOT gated: two differently voiced rigs
// legitimately read low there even when perfectly aligned (0.14 measured);
// it rides along in the log and poll payload as a diagnostic.
constexpr float kAutoOffsetMinSharpness = 2.0f;
// Lags under this are already aligned for any practical purpose (well under
// a sample's worth of imaging); don't power Align on over nothing.
constexpr float kAutoOffsetSilentMs = 0.05f;
}  // namespace

void TONE3000Processor::startAutoOffset() {
  // Offline renders must never print the probe's silence into the bounce,
  // and the measurement needs two live chains.
  if (isNonRealtime() || !stereoEnabled.load())
    return;
  autoOffset.arm();
}

void TONE3000Processor::cancelAutoOffset() { autoOffset.cancel(); }

// Message thread (UI poll). The analysis (a one-shot FFT over the capture)
// also runs here, never on the audio thread; the output stays muted until
// resume(), so the parameters below are always in place before the unmute.
juce::var TONE3000Processor::pollAutoOffset() {
  juce::DynamicObject::Ptr obj = new juce::DynamicObject();

  switch (autoOffset.state()) {
    case AutoOffset::State::FadeOut:
    case AutoOffset::State::Probing:
    case AutoOffset::State::Tail:
    case AutoOffset::State::Analyzing:
      obj->setProperty("state", "listening");
      obj->setProperty("progress", static_cast<double>(autoOffset.progress()));
      break;
    case AutoOffset::State::Captured: {
      const auto result = autoOffset.analyze();
      if (result.peakSharpness < kAutoOffsetMinSharpness) {
        autoOffset.resume();
        obj->setProperty("state", "timeout");
        // The metrics ride along for diagnostics (log scrapes, tests); the
        // UI only reads the state.
        obj->setProperty("confidence", result.confidence);
        obj->setProperty("peakSharpness", result.peakSharpness);
        juce::Logger::writeToLog("[AutoOffset] Rejected: confidence " +
                                 juce::String(result.confidence, 3) + ", sharpness " +
                                 juce::String(result.peakSharpness, 2) +
                                 " (disturbed capture or misalignment out of range)");
        break;
      }
      // ms → knob position, the StereoOffsetParams::fromNormalized inverse:
      // (value - 0.5) · 2 · 24 ms, positive = right chain delayed.
      const float norm = juce::jlimit(
          0.0f, 1.0f, 0.5f + result.offsetMs / (2.0f * StereoOffsetParams::kMaxOffsetMs));
      if (auto* param = parameters.getParameter("alignOffset")) {
        param->beginChangeGesture();
        param->setValueNotifyingHost(norm);
        param->endChangeGesture();
      }
      // Power Align on when there's a real correction to hear. An
      // effectively-zero result still rewrites the time (clearing a stale
      // knob value) but leaves the power switch alone.
      if (std::abs(result.offsetMs) >= kAutoOffsetSilentMs) {
        if (auto* param = parameters.getParameter("alignEnabled")) {
          param->beginChangeGesture();
          param->setValueNotifyingHost(1.0f);
          param->endChangeGesture();
        }
      }
      // Polarity: the tap sits upstream of the image matrix, so
      // result.inverted is the chains' absolute relative polarity and the
      // flip parameters must end up XOR-matching it. Toggling only the
      // Right flip preserves an absolute both-chain flip the user may have
      // set against the rest of the mix.
      bool polarityFlipped = false;
      auto* invLeft = parameters.getParameter("chainInvertLeft");
      auto* invRight = parameters.getParameter("chainInvertRight");
      if (invLeft != nullptr && invRight != nullptr) {
        const bool invertedNow = (invLeft->getValue() > 0.5f) != (invRight->getValue() > 0.5f);
        polarityFlipped = result.inverted != invertedNow;
        if (polarityFlipped) {
          invRight->beginChangeGesture();
          invRight->setValueNotifyingHost(invRight->getValue() > 0.5f ? 0.0f : 1.0f);
          invRight->endChangeGesture();
        }
      }
      // Everything is applied; let the output ramp back in.
      autoOffset.resume();
      obj->setProperty("state", "done");
      obj->setProperty("matchedMs", result.offsetMs);
      obj->setProperty("polarityFlipped", polarityFlipped);
      juce::Logger::writeToLog("[AutoOffset] Aligned chains (offset " +
                               juce::String(result.offsetMs, 3) + " ms, confidence " +
                               juce::String(result.confidence, 3) + ", sharpness " +
                               juce::String(result.peakSharpness, 1) +
                               (polarityFlipped ? ", polarity flipped)" : ")"));
      break;
    }
    case AutoOffset::State::RampBack:
    case AutoOffset::State::Idle:
      obj->setProperty("state", "idle");
      break;
  }
  return juce::var(obj.get());
}

// #########################
// DIAGNOSTIC LOG FILE
// #########################
// Mirrors juce::FileLogger::createDefaultAppLogger's path so the logger and the
// UI's copy/reveal actions always target the same file.
juce::File TONE3000Processor::getLogFile() {
  return juce::FileLogger::getSystemLogFileFolder()
      .getChildFile("TONE3000")
      .getChildFile("TONE3000.log");
}
