#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

#include "ImageGains.h"
#include "StereoOffset.h"

/**
 * The merge point of a merged stereo rig: mixes the two chains onto the bus
 * the shared tail lane processes. Runs inside the chain stage, at the chain
 * rate (48 kHz × oversampling factor).
 *
 * The merge joins the two *chains*, not necessarily the two *channels*: from
 * here on the blocks are shared, and the bus they run on is as wide as what
 * follows can use.
 *
 *  - Stereo bus (`stereoBus`): the chains are placed with the image matrix's
 *    balance × constant-power pan law, exactly as the post-chain image stage
 *    places two unmerged chains. At the default hard pans the Left chain is
 *    the bus's left channel and the Right chain its right, so IRs in the tail
 *    process each side on its own (a stereo IR in true stereo).
 *  - Mono bus: out = ½(balL·L + balR·R) on both channels, the image matrix's
 *    mono law. Used when something after the merge is mono by nature (a NAM
 *    in the tail) or the rig cannot reproduce stereo. ½(x + x) == x exactly
 *    in float: two chains carrying the same signal merge back to it bit for
 *    bit.
 *  - Band sum (`bands`): the chains carry the two bands of a frequency split
 *    (SplitCrossover.h), complementary parts of one signal, so they sum back
 *    at unity: out = balL·L + balR·R on both channels, whatever the bus
 *    width. With empty chains that is the split's input again (allpassed,
 *    magnitude-flat). Balance then tilts one band against the other, solo
 *    isolates a band, polarity flips one; the pans are inert, as on the
 *    mono bus.
 *
 * Everything that relates the two chains to each other has to act before
 * they are mixed, so it lives here rather than in the post-chain image
 * stage, in this order:
 *
 *  1. Align: the corrective delay on one chain (the align* parameters), by a
 *     StereoOffset prepared at the chain rate. Only the delay applies. The
 *     deck sections (wobble, crossover, diffuse) are held off whatever their
 *     parameters say: the shared blocks may sum the chains (a pan toward
 *     center, a NAM in the tail), where they would be a chorus, a low-band
 *     misalignment and a comb.
 *  2. Mix: the 2×2 matrix from imageMatrixGains: balance trim · solo ·
 *     polarity per chain, then the pans or the mono law.
 *
 * Gains are keyed by side (Left / Right): the two chains are symmetric and
 * neither owns the tail.
 * All four gains ride 20 ms smoothers (the image matrix's ramp), so balance
 * and pan moves, solos, polarity flips and the bus changing width (a tail
 * NAM toggled) glide instead of stepping.
 *
 * Audio thread only (correlation() is the one cross-thread read); zero
 * allocation after prepare().
 */
struct MergeMixerParams {
  float balance = 0.5f;  // outputBalance, normalized; 0.5 = centered
  float panLeft = 0.0f;  // chainPanLeft / chainPanRight; 0 = hard left
  float panRight = 1.0f;
  bool soloLeft = false;
  bool soloRight = false;
  bool invertLeft = false;
  bool invertRight = false;
  bool alignEnabled = false;
  float alignOffset = 0.5f;  // alignOffset, normalized bipolar; 0.5 = 0 ms
  bool stereoBus = false;    // false: mono law, pans inert
  bool bands = false;        // the chains are a split's two bands: unity sum, pans inert
};

class MergeMixer {
public:
  void prepare(double chainSampleRate, int maxBlockSize) {
    aligner.prepare(chainSampleRate, maxBlockSize);
    for (auto* gain : {&gainLtoL, &gainLtoR, &gainRtoL, &gainRtoR})
      gain->reset(chainSampleRate, kGainRampSeconds);
    snapTo({});
  }

  /** Jump straight to `params`: gains land without a ramp and the aligner
      restarts from idle. Only safe while the chain output is silent (the
      chain-edit fade that covers every merge set / clear / restore). */
  void snapTo(const MergeMixerParams& params) {
    const auto g = gainsFor(params);
    gainLtoL.setCurrentAndTargetValue(g.lToL);
    gainLtoR.setCurrentAndTargetValue(g.lToR);
    gainRtoL.setCurrentAndTargetValue(g.rToL);
    gainRtoR.setCurrentAndTargetValue(g.rToR);
    aligner.forceIdle();
  }

  /** Mixes the two chain signals in place: on return `left` and `right` hold
      the bus the tail processes (the same signal on both when the bus is
      mono). `numSamples` must not exceed the prepared block size. */
  void process(float* left, float* right, int numSamples, const MergeMixerParams& params) {
    aligner.setTarget(StereoOffsetParams::fromNormalized(params.alignOffset),
                      params.alignEnabled);
    if (aligner.isRunning()) {
      float* chains[2] = {left, right};
      juce::AudioBuffer<float> pair(chains, 2, numSamples);
      aligner.process(pair);
    }

    const auto g = gainsFor(params);
    gainLtoL.setTargetValue(g.lToL);
    gainLtoR.setTargetValue(g.lToR);
    gainRtoL.setTargetValue(g.rToL);
    gainRtoR.setTargetValue(g.rToR);
    for (int i = 0; i < numSamples; ++i) {
      const float chainL = left[i];
      const float chainR = right[i];
      const float lToL = gainLtoL.getNextValue(), rToL = gainRtoL.getNextValue();
      const float lToR = gainLtoR.getNextValue(), rToR = gainRtoR.getNextValue();
      const float busL = chainL * lToL + chainR * rToL;
      // Equal rows are one signal: the right side takes the left's value
      // rather than a second sum, which a compiler may round differently
      // (it is free to fuse either product into the add).
      const bool oneSignal = lToR == lToL && rToR == rToL;
      left[i] = busL;
      right[i] = oneSignal ? busL : chainL * lToR + chainR * rToR;
    }
  }

  /** Correlation of the two aligned chains just before the mix (-1..1), for
      the align panel's meter; 1 while Align is off. Readable from any
      thread. */
  float correlation() const { return aligner.correlation(); }

private:
  static ImageGains gainsFor(const MergeMixerParams& p) {
    const bool stereo = p.stereoBus && !p.bands;
    return imageMatrixGains(stereo, !stereo, p.balance, p.panLeft, p.panRight, p.soloLeft,
                            p.soloRight, p.invertLeft, p.invertRight, p.bands ? 1.0f : 0.5f);
  }

  static constexpr double kGainRampSeconds = 0.02;

  StereoOffset aligner;
  juce::LinearSmoothedValue<float> gainLtoL{0.5f};
  juce::LinearSmoothedValue<float> gainLtoR{0.5f};
  juce::LinearSmoothedValue<float> gainRtoL{0.5f};
  juce::LinearSmoothedValue<float> gainRtoR{0.5f};
};
