# Dynamic Amp

Dynamic Amp gives a NAM block controls based on two to six captures of one amp or pedal. The current model is the starting sound. Turning the feature off returns to that model.

## Set up a block

1. Load a tone with several 48 kHz A2 models, or load a local folder of A2 files as one tone. For a catalog tone, sign in and let its model list load.
2. Open **Dynamic Amp** on the NAM card. Use the same cabinet, microphone and recording setup. The first row holds the current model. Leave **Channels** off for a single channel.
3. In **Auto**, check the settings read from the capture names. For example, `Atlas Gain 2` and `Atlas Gain 8` supply Gain from 2 through 8. In **Manual**, enter measured values from 0 to 10. Leave unknown controls blank. Within each channel, use the same controls on every row and a different combination of values per capture.
4. Select **Enable**. The previous sound keeps playing while the files load and the processor checks the set. If the check fails, choose more closely matched takes. Use **Edit captures** to change the set later.

Only controls that vary appear. Choosing another model from the ordinary model selector takes the block back to a single model.

## Switch channels or pedal modes

Turn on **Channels** to group captures. Auto recognizes names such as Clean, Crunch, Dirty, Lead, Rhythm, Overdrive, Ch1 and Channel 2. Check the proposed rows before enabling. For other names, choose **Manual** and type a channel name of up to 16 characters for each capture. Repeat a name to group its settings. The six-capture limit applies to the whole block.

For example, load one Clean capture and two Dirty captures at Drive 2 and 8. Choose Dirty, turn Drive to 5, switch to Clean, then switch back. Dirty returns to 5. Clean plays the one measured sound. Each channel blends only its own captures. Switching starts a 30 ms crossfade between running models. **Match Drive** and the held-out blend check apply only with Channels off.

## Name pedal controls

Auto recognizes settings such as `Drive2 Tone3 Level4` or `Dist5 Filter2 Volume3`. In Manual, edit the column headings to match the pedal. Each name must be unique and fit in 12 characters. The names apply to the whole block. A name describes the measured control. It does not add a separate effect.

The MIDI targets keep their original names. Drive, Distortion, Fuzz and Sustain use the Gain slot. Tone uses Bass, Filter uses Mid, Mix or Blend uses Treble, Attack uses Presence, Bias uses Depth, and Level or Volume uses Master. If two controls need the same slot, use two separate columns in Manual.

## Choose the next capture

The suggestion below the table gives you one change to make on the physical amp. Keep the rest of the recording setup fixed. It updates as you select files or enter values. It never changes your selection.

- If Gain 2 and Gain 8 are your only settings, record Gain 5 next. On an uneven sweep, Dynamic Amp picks the midpoint of the widest gap.
- If Gain and Bass always move together, the table recommends a row to copy and one dial to change. For example, with Gain 2 / Bass 3 and Gain 8 / Bass 7, record Gain 8 / Bass 3. That pair lets you hear Gain change with Bass held steady.
- When every dial has been varied separately, complete any missing combinations before adding finer steps. At six captures, keep extra takes for comparison or replace a row to try a different selection.

## Read the dials

The white dots under a dial mark the selected model settings. Yellow shows the current position. **At model position** means one loaded model matches every dial at once. That model may come from a physical measurement or an offline prediction. **Estimated between captures** means the block is interpolating. In a sparse set, every dial can sit on a white dot while the combination is still an estimate.

With at least three captures and just one dial changing, the loader can check how well **Blend** predicts a known setting. For example, it leaves Gain 5 out of a 2, 5, 8 sweep, estimates the response from 2 and 8, then compares it with the Gain 5 model. Smaller errors mean a closer match on those test signals. If the error is large, check the dial labels and recording levels, then try shorter intervals near the displayed setting. The loaded Gain 5 model still plays at that setting.

The check shows the largest RMS difference as a percentage of the held-out model's RMS. It covers each interior position, both model tiers and two input levels. It uses the existing polarity-corrected, DC-removed loader probes before normalization or Match Drive. Models must agree on input calibration for this comparison. The check measures consistency within the set. It cannot establish the sound of the physical amp at an unrecorded setting. Neither the result nor the suggested setting is saved in presets.

## What you hear

At a model position you hear the corresponding model, with the block's normal calibration and loudness options. Between settings you can choose how the block uses the models. Leave normalization off to hear the captured level differences, including changes in master volume.

**Match Drive** is available when only Gain varies. For example, choose nearby Gain 4 and Gain 6 captures from the same channel, select Match Drive, then Enable. At Gain 5, the quieter model can receive a hotter input and the driven model a softer one. Both networks respond to the new input before their outputs mix. The loader estimates this relationship from the files. It never uses your live guitar as a test signal.

**Blend** keeps the original model inputs and mixes their outputs. New and existing banks use Blend until you edit them and select Match Drive. Large jumps such as Gain 0 to Gain 10 can exceed the measurement range. Try adding an intermediate capture. The block uses Blend for any pair it cannot match reliably, or for sets that vary more than one control. The status line reports whether it found a match. The result is an estimate. Two captures cannot establish the real knob taper or the behavior of an unmeasured tone stack.

For a complete grid, the nearest measured settings on each axis define a linear blend. A four-capture rectangle with low and high Gain and Bass, for example, gives a bilinear blend. Sparse sets use inverse squared distance across the measured points. If every higher Gain capture also has higher Bass, the two controls cannot fully separate those effects. A take with high Gain and low Bass would supply missing information.

Every selected engine processes the signal continuously, including captures with zero weight. More captures, full-size models, two voices and oversampling increase CPU use. Start with two captures and the lite tier on a slower device.

## MIDI and recall

Map **Amp Channel** to a MIDI note to step through the channels in first-row order and wrap back to the first. A CC selects a channel directly. With four channels, use 0–31, 32–63, 64–95 and 96–127. The first enabled, loaded bank with multiple channels responds. If a channel and dial change arrive in one audio block, the channel changes first.

Map an expression pedal to a dial in MIDI settings. CC values span the captured range. A learned note toggles between endpoints. Each mapping addresses the first enabled bank exposing that control, in Head, Left, Right, Tail order. The right lane participates only in stereo mode. If the selected channel lacks the dial, the message has no effect.

The bank, its settings and the model files travel with presets, preset backups and DAW state. MIDI mappings follow the session. Editing the layout or dragging a knob supports chain undo. Performance MIDI moves do not fill the undo stack. A save while a new bank is loading keeps the last committed settings. Replacement banks retain each shared control's latest position as a fraction of its range. Older projects continue to use a single model.

## Implementation notes

The loader builds and probes the bank off the audio thread. Within each channel it compares each pair at two drive levels in both size tiers and rejects weak or time-shifted matches. Separate channels can sound very different. The loader rejects silent channels and corrects clear polarity reversals, but does not require close agreement between channels. Check transitions by ear, especially when captures differ in timing or level.

Presets and projects keep the selected channel and the dial positions of every channel. Older builds without channel support can play the original capture. Save a separate copy before editing in an older build.

For a Gain sweep the loader probes each model with a repeated, rising waveform in both tiers. It compares first differences at input offsets up to 12 steps of about 1 dB. Neighbors must agree on input calibration and shift (within one step). The match must exceed 0.995 correlation, improve it by more than 0.001 and cut the correlation error by over 75%. Each input correction stays within the measured shift (at most a factor of four in either direction) and tapers back to unity as the capture leaves the mix. It ramps over 30 ms. The processor resets the engines after probing. No new models or training files are needed.

Each engine uses the existing per-model calibration, level smoothing, phase interleaving and voice scheduling. Weights ramp together for 30 ms. The shared input gain and optional pre-EQ run before the bank. Post-EQ, dry/wet mix and output gain run once after summing. The bank adds no lookahead. A failed restore plays the original model when available and retains the bank settings and available files for retry.

The `DynamicAmpTest.*` and `CaptureGridTest.*` filters in `DspTests` cover the processor and grid respectively.

## Learn settings between captures

For a repeatable sweep, use the [offline Dynamic Amp fitter](../../tools/dynamic_amp/README.md). Train on fixed positions of one or two controls. Set aside other real positions before training so you can test the result. The fitter writes an ordinary A2 Lite bank only if it passes those checks. Open its folder as one local tone and check the names in Auto.

The marks in the editor indicate the model files you loaded. A file generated by the fitter represents a prediction, even when the editor lands exactly on it. Keep the validation report with the files. A pair of endpoint recordings alone cannot tell you how a physical amplifier behaves in the middle.
