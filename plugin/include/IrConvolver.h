#pragma once

#include <juce_dsp/juce_dsp.h>

#include <array>
#include <vector>

/**
 * Zero-latency convolution with a base-rate IR of up to about a second: a
 * cab, or the head of a long reverb (IrTail.h takes the rest).
 *
 * The first kBlock taps are a plain FIR filter, so a sample is out as soon as
 * it is in. The other taps are cut into partitions of kBlock taps and
 * convolved in the frequency domain, one block behind the input, which is
 * exactly where they start to matter. All partitions but the first only need
 * input that is at least a block old, so their products are spread evenly
 * over the samples of the block in between.
 *
 * The transforms run once per kBlock samples, whatever block size the host
 * promised and however its callbacks line up with the partitions, and the
 * output is bit-identical however the stream is cut into callbacks.
 *
 * Two channels that carry the same signal through a mono IR (every mono
 * chain) are convolved once. The first sample that differs splits them, and
 * they join again once everything the convolver remembers is the same.
 */
class IrConvolver {
public:
  static constexpr int kBlock = 256;

  /** `kernel` is the IR at the rate process() runs at: one channel for every
      audio channel, or one per channel. Allocates; not RT-safe. */
  explicit IrConvolver(const juce::AudioBuffer<float>& kernel);

  /** Convolve one or two channels in place. RT-safe, any number of frames. */
  void process(const juce::dsp::AudioBlock<float>& block) noexcept;

  /** Forget all input. RT-safe. */
  void reset() noexcept;

private:
  struct Kernel {
    std::array<float, kBlock> head{};  // the first taps, in reverse
    std::vector<float> spectra;        // the partitions, see kSpectrum in the .cpp
  };
  struct Channel {
    std::array<float, 2 * kBlock> input{};    // the last whole block, then the one coming in
    std::array<float, kBlock> tail{};         // what the partitions add to the block coming in
    std::array<float, 2 * kBlock> product{};  // the same for the next block, in progress
    std::vector<float> spectra;               // of the last `partitions` pairs of input blocks
    int position = 0;                         // frames of the current block taken so far
    int slot = 0;                             // where the next input spectrum goes
    int bandsDone = 0;                        // how much of `product` is complete
  };

  void processChannel(Channel& channel,
                      const Kernel& kernel,
                      float* samples,
                      int numSamples) const noexcept;
  void multiplyBands(Channel& channel, const Kernel& kernel, int end) const noexcept;
  void finishBlock(Channel& channel, const Kernel& kernel) const noexcept;

  int partitions = 0;
  std::vector<Kernel> kernels;
  std::array<Channel, 2> channels;
  bool channelsMatch = true;  // channel 1 is a copy of channel 0 and is not computed
  int matchingFrames = 0;     // while it is computed: how long the inputs have been equal
};
