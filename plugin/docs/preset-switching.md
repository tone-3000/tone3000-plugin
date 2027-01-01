# Switching prepared presets

For live use, save a preset after all its models have loaded. Check both sounds at playing volume, then switch between them while a note rings out. A sound that needs to download a missing model can still take much longer to load.

## What changes during playback

The outgoing amp continues to play during background preparation. Once the incoming rig is ready, a short whole-output fade covers the change of engines, level, mix, normalization and routing. A block that already has a prepared engine comes back at the saved level. Ordinary knob movements still glide. With a fixed callback size, the outgoing switch ramp ends on a callback boundary so that the rest of the buffer does not have to be silent.

The ready path releases the mute before it disposes of the old rig, writes its summary to the log or tells the host about the new program. Loads that actually have to run after the switch retain their diagnostics and bounded wait. A delayed or unavailable file, a changed audio device or a stalled host can still extend a switch. This is a fade through zero. It does not keep two complete rigs rendering, preserve every effect tail, or promise sample-accurate footswitch timing.

## Measure a switch

Run the Release DSP tests from the project root using the platform's usual build steps. For a repeatable comparison, run the built DspTests executable with the following arguments.

~~~sh
DspTests --gtest_filter=GaplessPresetTest.*
DspTests --gtest_filter=GaplessPresetTest.StagedAmpAndCabReachSavedLevelsWithoutASecondFade --gtest_repeat=3
~~~

Compare builds on the same machine. To measure a clean baseline at 39e0060, copy only the new gapless test source and its SwitchRamp.h helper into a disposable baseline checkout before building. The filtered processor test exercises the baseline processor. The helper is for the separate ramp unit test.

The test uses the real processor, two local amp and cabinet pairs, both A2 sizes and a continuous 250 Hz sine. Each pass makes eight switches at 48 kHz with 256 frames per stereo callback. For staged changes the test deliberately withholds delivery for two callbacks and checks that the original rig is still active.

- **quiet** counts the longest consecutive run where the quieter channel is below 5% of the smaller settled peak. Divide frames by 48 for milliseconds. Fades and natural zero crossings count.
- **zero** counts consecutive frames where either channel is exactly zero. **outside** measures the quiet run excluding callbacks that touched the mute.
- **mute** is elapsed time in milliseconds from requesting the fade to releasing it. **call** measures only the synchronous loadPreset call in microseconds. The worker and the host can add time after this call returns.
- **reload** flags a switch that waited on a model load under the mute. The test also checks reported latency, model identities, saved sizes, finite samples and repeat visits to the same rig.

Check the actual interface, DAW, pedals and presets before a show. Record both channels and the control event together to measure the end-to-end delay for that setup.
