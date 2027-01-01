#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>
#include <tuple>
#include <utility>

// The gain law for placing the two stereo chains on a bus: per-chain balance
// trims, solo and polarity, then either the constant-power pan blend or a
// mono sum. One definition, shared by the post-chain image matrix
// (Processor.cpp, processImageStage) and the mid-chain merge (MergeMixer.h),
// so two chains are panned, and summed to mono, by the same law wherever
// the mix happens.

// Constant-power pan gains for a chain at position `pan` (0 = hard left,
// 1 = hard right): cos into the left output, sin into the right. The hard
// positions are exact (float cos(π/2) is -4e-8, not 0), so the default pans
// are the identity bit for bit.
inline std::pair<float, float> constantPowerPanGains(float pan) {
  if (pan <= 0.0f)
    return {1.0f, 0.0f};
  if (pan >= 1.0f)
    return {0.0f, 1.0f};
  const float angle = juce::jlimit(0.0f, 1.0f, pan) * juce::MathConstants<float>::halfPi;
  return {std::cos(angle), std::sin(angle)};
}

// Per-chain balance gain: the balance trim (0.5 = centered) applies up to
// ±12 dB opposing between chain 0 (Left) and chain 1 (Right).
inline float balanceChainGain(float balance, int chain) {
  const float trimDb = (balance - 0.5f) * 24.0f * (chain == 0 ? -1.0f : 1.0f);
  return juce::Decibels::decibelsToGain(trimDb);
}

// The four gains of the post-chain image matrix: per-chain balance trims
// multiplied into the constant-power pan gains. The balance applies to the
// *chains* (pre-pan), so it matches chain levels rather than tilting the
// output bus; an output-channel trim couldn't re-balance the chains once
// the pan blend has mixed them. When pan is inactive (mono+spread) the pan
// part is the identity and the matrix reduces to a diagonal L/R tilt.
// A solo zeroes the other chain's trim (engaging one clears the other in
// the UI; both on via MIDI leaves both audible), and a polarity invert
// negates its chain's trim. Riding the matrix smoothers makes both
// click-free: the mute glides, and a sign flip glides through zero.
//
// `foldToMono` (stereo chains on a rig that can't reproduce stereo, see the
// image stage) reconfigures the matrix into a mono sum: both chains land on
// both outputs at half their trim, ½(balL·L + balR·R), exactly what a host
// produces when it folds a stereo bus down to mono at the default hard
// pans. The ½ keeps levels consistent across rigs: a rig moved from a
// stereo to a mono track doesn't jump, and one chain duplicated into both
// lanes sums back to its mono-mode level. Balance/solo/invert shape the
// blend as usual; the pans are inert (the UI dims them).
//
// `foldGain` is the share each chain gets in that sum. ½ suits two chains
// fed the same signal. The two bands of a frequency split (SplitCrossover.h)
// are complementary parts of one signal, so they fold at 1: L + R is the
// split's input again, magnitude-flat.
struct ImageGains { float lToL, lToR, rToL, rToR; };
inline ImageGains imageMatrixGains(bool panActive, bool foldToMono, float balance,
                                   float panLeft, float panRight, bool soloLeft,
                                   bool soloRight, bool invertLeft, bool invertRight,
                                   float foldGain = 0.5f) {
  float balL = soloRight && !soloLeft ? 0.0f : balanceChainGain(balance, 0);
  float balR = soloLeft && !soloRight ? 0.0f : balanceChainGain(balance, 1);
  if (invertLeft)
    balL = -balL;
  if (invertRight)
    balR = -balR;
  if (foldToMono)
    return {foldGain * balL, foldGain * balL, foldGain * balR, foldGain * balR};
  float pLtoL = 1.0f, pLtoR = 0.0f, pRtoL = 0.0f, pRtoR = 1.0f;
  if (panActive) {
    std::tie(pLtoL, pLtoR) = constantPowerPanGains(panLeft);
    std::tie(pRtoL, pRtoR) = constantPowerPanGains(panRight);
  }
  return {balL * pLtoL, balL * pLtoR, balR * pRtoL, balR * pRtoR};
}
