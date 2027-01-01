# Dual Cab

Open a loaded IR block and select **DUAL CAB** beside its power button.
A is the block's usual IR. Add a second IR in either of two ways.

* **LOAD WAV** opens the local file picker for B.
* **COPY A** pins the current IR in B. Choose another model in A's picker,
  or use the block's swap button to choose another IR tone. This also works
  with catalog models and local folders.

Closing the panel leaves both IRs running. The yellow **DUAL CAB** button
indicates an active pair. **CLEAR** removes B and returns the block to its
original single-IR processing. Swapping the block to a NAM also removes the
pair. Undo restores the previous settings.

## Dial in a pair

**Blend** runs from A alone to B alone. At the centre, each contributes
half its signal, so two identical IRs at their default settings sound as
loud as one. The block's ordinary **Mix** control sets the dry/wet balance
of the combined signal.

| Control | Effect |
| --- | --- |
| Level | Adjusts the branch from −24 to +24 dB before blending. |
| Pan | Attenuates the opposite channel. The centre leaves both channels at unity. |
| Delay | Delays that IR by 0 to 10 ms. Delay whichever microphone arrives earlier. |
| INV | Flips the polarity of that branch. Try this if the pair sounds thin. |
| Low cut | Rolls off lows below 20 to 1,000 Hz. Turn fully left to switch it off. |
| High cut | Rolls off highs above 1 to 20 kHz. Turn fully right to switch it off. |

For a quick alignment check, centre both pans, match the levels and set
Blend to 50%. Invert one branch and adjust the delay for the deepest
cancellation. Turn inversion back off and listen to the result. Different
microphones or speakers may never cancel completely.

Pan applies where the block feeds a stereo image. On a mono output, in
individual stereo-chain lanes, in Dual Mono, before a downstream NAM,
or with the block set to mono, the pair stays centred. Spread placed after
the chain builds its image from the left channel, so pan also stays centred
there. The saved pan settings take effect again when stereo is available.
A stereo IR uses its own left and right kernels under the same routing
rules as a single IR.

## Processing and storage

Both convolvers receive the same input after block input gain and any
pre-EQ. They share the block's 48 kHz processing stage, including when
oversampling is enabled. Each IR keeps its own normalization and short-cab
pad. The sum goes through any post-EQ, then the block's Mix and Out controls.
Both engines stay warm at the ends of Blend, so a pair costs more CPU than
one IR. The delay is a musical effect and adds no host compensation.

A replacement loads in the background. If it fails, the previous pair
keeps playing. The block stores B as a local copy with its own name.
Presets and DAW projects include its bytes in the block's model cache.
Settings-only undo snapshots keep the local stash reference.

If a restore cannot load B from the embedded audio or local copy, the panel
shows **Could not load IR**. A plays alone at its normal single-IR level,
even if Blend was saved at 100% B. Use **LOAD WAV** to restore B with the
saved settings, or **CLEAR** to remove them. Older presets without a mixer
use the original single-IR path.

The processor tests use `CabMixerTest.*`. Native UI tests run with
`UiTestbed --selftest`. To inspect the three mock views, run
`UiTestbed --capture out cab-detail cab-mixer-empty cab-mixer`.
