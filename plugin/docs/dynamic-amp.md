# Dynamic Amp

Dynamic Amp gives a NAM block controls based on two to six captures of the same amp. The current model is the starting sound. Turning the feature off returns to that model.

## Set up a block

1. Load a tone with several 48 kHz A2 models, or load a local folder of A2 files as one tone. For a catalog tone, sign in and let its model list load.
2. Open **Dynamic Amp** on the NAM card. Choose captures made with the same channel, cabinet, microphone and recording setup. The first row holds the current model.
3. In **Auto**, check the settings read from the capture names. For example, `Atlas Gain 2` and `Atlas Gain 8` supply Gain from 2 through 8. In **Manual**, enter measured dial values from 0 to 10 for each row. Leave unknown controls blank throughout. Every row must describe the same controls, and each set of values must be unique.
4. Select **Enable**. The previous sound keeps playing while the files load and the processor checks the set. If the check fails, choose more closely matched takes. Use **Edit captures** to change the set later.

Only controls that vary appear. Gain, Bass, Mid, Treble, Presence, Depth and Master are available when the captures support them. Choosing another model from the ordinary model selector takes the block back to a single model.

## What you hear

At a measured setting you hear the corresponding model, with the block's normal calibration and loudness options. Between settings you hear a weighted mix of model outputs. The software does not train a new network or infer the physical circuit. Leave normalization off to hear the captured level differences, including changes in master volume.

For a complete grid, the nearest measured settings on each axis define a linear blend. A four-capture rectangle with low and high Gain and Bass, for example, gives a bilinear blend. Sparse sets use inverse squared distance across the measured points. If every higher Gain capture also has higher Bass, the two controls cannot fully separate those effects. A take with high Gain and low Bass would supply missing information.

Every selected engine processes the signal continuously, including captures with zero weight. More captures, full-size models, two voices and oversampling increase CPU use. Start with two captures and the lite tier on a slower device.

## MIDI and recall

Map an expression pedal to a Dynamic Amp control in MIDI settings. CC values span the captured range. A learned note toggles between endpoints. Each mapping addresses the first enabled bank exposing that control, in Head, Left, Right, Tail order. The right lane participates only in stereo mode. A missing control has no effect.

The bank, its settings and the model files travel with presets, preset backups and DAW state. MIDI mappings follow the session. Editing the layout or dragging a knob supports chain undo. Performance MIDI moves do not fill the undo stack. A save while a new bank is loading keeps the last committed settings. Replacement banks retain each shared control's latest position as a fraction of its range. Older projects continue to use a single model.

## Implementation notes

The loader builds and probes the bank off the audio thread. It compares each pair at two drive levels in both size tiers. A consistent global polarity reversal can be corrected. Weak or time-shifted matches are rejected. This reduces cancellation risk, though two probes cannot predict the phase response to every performance.

Each engine uses the existing per-model calibration, level smoothing, phase interleaving and voice scheduling. Weights ramp together for 30 ms. The shared input gain and optional pre-EQ run before the bank. Post-EQ, dry/wet mix and output gain run once after summing. The bank adds no lookahead. A failed restore plays the original model when available and retains the bank settings and available files for retry.

The `DynamicAmpTest.*` and `CaptureGridTest.*` filters in `DspTests` cover the processor and grid respectively.
