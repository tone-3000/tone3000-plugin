# Rig Budget

Compare Lite and Full on the riff you actually play. Rig Budget runs the desktop TONE3000 processor offline and lets you listen before you save a new preset. It never switches tiers while you play.

This optional command-line tool is outside the normal plug-in and app builds. It uses no audio device or online service. Keep your recordings and model files local unless you have permission to share them.

## Try it

Configure a Release build as for the desktop plug-in. From the repository root, build the target and run the included checks. With a single-configuration generator the executable lives under `build/tools/rig-budget`. With a multi-configuration generator use its Release subfolder.

```sh
cmake --build build --config Release --target RigBudget
build/tools/rig-budget/RigBudget --self-test
build/tools/rig-budget/RigBudget --example Example
build/tools/rig-budget/RigBudget "Example/Amp and cab.t3kpreset" Example/riff.wav Listen 128
```

On Windows use `RigBudget.exe`. The example combines a synthetic plucked riff with the repository's A2 amp and cab IR test fixtures. Choose a **new folder** under an existing directory for each command that creates files. Existing destinations are refused.

1. Open `Listen/listen.html` in a browser while the command waits.
2. Switch between **Play A** and **Play B**. The first play starts a loop of up to three seconds. Switching keeps your position. The labels are randomized.
3. Choose **Reveal settings and timings**. Check the original and alternative block positions, callback times and deadline misses. Keep the original if you prefer the sound or the result is unclear.
4. Press Enter in the terminal to finish with the report alone. Type **SAVE** and press Enter to write the alternative to `Listen/Variant/Performance.t3kpreset`. It has its own ID and a new display name. Import it separately in TONE3000. Your original stays in place. A closed input stream never authorizes a save.

The two WAVs sit beside the page. If a browser cannot play local files, audition them directly. Only the listening copies are level-matched and faded at the edges. Recheck actual output level when you load a saved variant.

## Use your own rig

```sh
RigBudget "My rig.t3kpreset" dry.wav RiffReview 64
```

- Save the rig after the models finish loading. Use a current preset up to 64 MiB with embedded 48 kHz A2 models and WAV impulses. At least one audible capture must offer both Lite and Full. Single-size A2 models stay in the chain at their original setting.
- Use a 2 to 15 second mono, 48 kHz WAV direct recording with both quiet and hard playing. Silence and non-finite samples are rejected. The callback size can be 32, 64, 128, 256 or 512 frames. The default is 128.
- Head, left, right and tail lanes, cabinet IRs and the faceplate run through the normal processor. Inactive right lanes, bypassed blocks and blocks at zero mix are never reduced. The tool rejects missing assets, Dynamic Amp, external plug-ins and additional effect slots instead of measuring a partial rig.
- The processor uses its default machine settings, including no oversampling and no input calibration. This isolates the comparison from machine preferences. It does not measure your DAW, driver, device buffers or other applications.

## Find the fastest setting within sound limits

```sh
RigBudget --optimize 15 1.0 "Example/Amp and cab.t3kpreset" Example/riff.wav Optimize 128
```

Rig Optimizer looks for the lowest median callback time even when your saved settings already fit. The two numbers after `--optimize` set independent limits. Choose them for your own riff. These examples do not imply that a change is inaudible.

- **15** allows a residual of up to 15% of the original RMS. The tool matches the overall stereo RMS first, subtracts the waveforms sample by sample and divides the residual RMS by the original RMS. Enter a percentage from 0 to 200.
- **1.0** allows the actual RMS output to move up or down by at most 1 dB before matching. Enter a magnitude from 0 to 120 dB. A pure 6 dB drop would pass the first check and fail this one. Saved presets receive no gain correction.

The tool tests every Lite and Full combination on up to four adjustable captures. This includes mixed settings that raise one block to Full and lower another to Lite. Four adjustable captures mean 16 settings and 80 complete renders. Start with a short DI. Larger searches are refused.

Each render must meet both sound limits against the first render of your saved rig. If the original itself varies beyond those limits, the tool keeps it. Alternatives must meet all of these conditions.

- Every pass finishes with p99 at or below 80% of the callback budget. No callback misses its deadline.
- The slowest pass by p50 beats the original's fastest pass by p50. The median of five p50s drops by at least 5%, and the median p99 also improves.

The lowest median p50 wins. Ties favor lower median p99, then smaller worst residual and smaller worst level change, then enumeration order. The result applies to this recording, buffer size and machine. A quiet section or a short transient can still sound different even if the whole recording measures close.

When a setting qualifies, use the same blind player and **SAVE** prompt as above. Otherwise the command exits with only `results.json` and a null `alternative`. Each trial includes its status, worst differences and signed per-pass level changes in dB. A positive change means louder. The first trial is the original, and a winning `alternative` is a zero-based index into `trials`.

## Read the default comparison results

The search starts with your saved settings. It tries each audible Full block at Lite separately, then all of them together. If every adjustable block already uses Lite, it checks available headroom for Full. The search handles up to eight changes at once. It does not enumerate every possible combination.

A silent or non-finite alternative in optimizer mode is rejected in the report. An unusable original or a failed model load stops the run.

In both modes each valid plan gets five passes, reversing order on alternate passes. Each pass loads a fresh processor, verifies the embedded models and lets the fades settle with at least 200 ms of silence. Only the complete `processBlock` call is timed. The last callback is zero-padded if needed. The output retains the exact input length.

`results.json` contains the per-pass median (p50), 99th percentile (p99), maximum in microseconds, callback count and deadline misses. At 48 kHz a 64-frame callback has about 1.33 ms. The page shows the median of the five p99s, plus the total number of missed deadlines.

A plan fits when it stays within 80% of that budget at median p99 and misses no deadlines in any pass. If your original rig already fits, the tool recommends keeping it over a reduction to Lite. You can still audition the alternative.

A reduction must also beat the original's median p99, with every candidate p50 below every original p50. Among qualifying reductions the tool picks the smallest stereo waveform difference after matching overall RMS. When every adjustable block already uses Lite, it prefers the most Full blocks that fit. If no plan qualifies, the page recommends keeping the original and lets you hear the lowest-p99 alternative.

The preview uses the passage with the highest residual energy from the first pair of renders after matching overall RMS. The player then fades the excerpt edges, matches RMS again on those exact excerpts and applies the same peak reduction to both. A waveform difference cannot predict which sound you will prefer. Repeat the test under normal system load before relying on the result.

## Render a teaching pair

```sh
RigBudget --print-only "Example/Amp and cab.t3kpreset" Example/riff.wav Training
```

This separate mode renders the saved settings once. It exports sample-aligned 48 kHz mono float WAVs named `dry.wav` and `teacher.wav`, plus `seed.nam`, a byte copy of the first compatible active A2 Lite or Lite + Full capture. Use only material you are entitled to train on.

Rig to NAM requires NAM version `0.7.0` and an explicit `sample_rate` of `48000` on the file and every submodel. The last weight of each model must have an absolute value of at least `1e-12`. Full-only and older playable captures still shape the sound, but the tool skips them when choosing the seed. If no capture qualifies, it stops before writing any files.

Use a mono DI lasting 4 to 120 seconds. Keep a single mono chain with active A2 captures and optional short cabinet impulses. Turn off Gate, Pitch, Spread and Align. Remove bypassed and parked models and center Balance. The tool refuses stereo processing, long reverb IRs, latency and unequal output channels. Even a cabinet-tagged impulse must be at most one second long. On each channel at most 0.01% of its energy can remain from frame 4096 at 48 kHz (about 85 ms) onward. It adds no automatic trimming, level normalization or tail extension. Leave silence at the end of the DI if the model response needs to ring out.
