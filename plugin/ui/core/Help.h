// Hint-bar copy (port of helpText.ts). Every control
// publishes a one-line hint while hovered; all wording lives here so it stays
// consistent. Desktop copy is authored once and re-worded for touch devices
// in a single pass (`Right-click` -> `Touch and hold`, `click` -> `tap`).
#pragma once

#include <functional>

#include <juce_core/juce_core.h>

namespace t3k::ui::help {

enum class Key {
  // Faceplate: gains (the inputMode* rows are the input-mode menu's entries)
  inputLevel, inputMode, inputModeSum, inputModeStereo, inputModeDualMono, inputModeLeft,
  inputModeRight, outputLevel, outputBalance, autoBalance,
  // Faceplate: gate, pitch shift, tone stack, stereo image (spread / align)
  gate, gatePower, gateRelease, gateHold, gateRange,
  pitch, pitchPower, pitchStep, pitchTonality, pitchWindow, pitchMix,
  toneBass, toneMiddle, toneTreble, tonePower,
  spreadOffset, spreadWobble, spreadWobblePower, spreadCrossover, spreadCrossoverPower,
  spreadDiffuse, spreadPre, spreadAdvert, spreadPower, imageCorrelation, spreadMonoOutput, spreadDualMono,
  alignOffset, alignWobble, alignWobblePower, alignCrossover, alignCrossoverPower,
  alignDiffuse, alignAdvert, alignPower, autoAlign,
  // Faceplate: loudness match (the trim, its power and auto button; the
  // deck's reference button and readout, and the A/B compare cells)
  matchTrim, matchPower, matchAuto, matchReference, matchReferenceLevel, compareA, compareB,
  // Top bar
  tuner, undo, redo, settings, account, monoMode, stereoMode,
  // Presets
  presetPrev, presetNext, presetBrowse, presetSave, presetNew, presetRename, presetDelete,
  presetReorder, presetDrag, presetPcToggle, presetPc,
  // Tone browser
  browserSearch, browserSearchProfile, browserMoreFilters, browserFewerFilters, browserVerified, browserProfile, browserGear,
  browserSort, browserFormat, browserTags, browserMakes, browserCreators, browserCalibrated,
  browserClearFilter, browserProfileLocked, browserCalibratedIr, browserBackToTrending,
  browserAudio, browserAudioRemove, browserAudioRetry, browserAudioChoose,
  browserAudition, browserAuditionStop,
  // Sign-in screen
  signInBack, signInCopyLink, signInPhone, signInNewCode, signInRetry, signInDismiss,
  // Chain gallery
  addTile, closeToneBrowser, copyBlock, pasteBlock, loadFileTile, loadFolderTile, blockPower,
  retryLoad, swapTone, removeBlock, panLeft, panRight, panLink, monoSum, panMonoSum, soloLeft,
  soloRight, invertLeft, invertRight, swapChains, routingGap, branchJunction, mergeJunction,
  branchHere, mergeHere, mergedSum, panMerged, alignDeckMerged,
  // Block card
  blockIn, blockOut, blockOutIr, blockMix, blockNormalize, blockNormalizeOverridden, blockSize,
  irStereo, irMonoUser, irMonoFile, irMonoNamAfter, irMonoStereoChains, irMonoDualMono, irMonoOutput,
  irMonoSpread,
  blockSizeChip, blockCalibrated, blockUncalibrated, eqToggle, toneInfo, toneInfoLogin, viewOnT3k,
  favoriteTone, unfavoriteTone, eqSlidersView, eqCurveView, eqReset, eqPre, eqPower, shareTone,
  modelSelectSignedOut, backToChain,
  // EQ editor
  eqFader, eqFaderPass, eqDot, eqFreqChip, eqGainChip, eqQChip,
  // Meters
  clipDot,
  // The hint bar itself
  cpuLoad, hideHints,
};

// The (touch-reworded when applicable) copy for a key.
const juce::String& text(Key key);

// Gallery tile: leads with the tone's own name.
juce::String toneTile(const juce::String& title);
// Curve-type selector buttons in the EQ editor.
juce::String bandType(const juce::String& label);

// A control's name from its hint, for screen readers: the lead before the
// first ": " ("Undo: step back..." -> "Undo"), or the whole hint without one.
juce::String lead(const juce::String& hint);

// A hint as a screen reader's help: without a lead that repeats the
// control's name ("Undo: revert last chain edit." after "Undo" becomes
// "Revert last chain edit."), so the name is not spoken twice. The hint bar
// keeps the full hint.
// Desktop "Right-click: advanced." also names Shift+F10, the keyboard way.
juce::String spokenHelp(const juce::String& name, const juce::String& hint);

// Speak a status change that only paints somewhere else (a toast, a banner,
// results landing) through the platform's screen reader, if one is running.
// Interrupts nothing: it queues after whatever is being read.
void announce(const juce::String& text);

// Also hand every announcement to `observer` (nullptr stops). For the UI
// self-tests, which check what would be spoken; the product never sets it.
void observeAnnouncements(std::function<void(const juce::String&)> observer);

}  // namespace t3k::ui::help
