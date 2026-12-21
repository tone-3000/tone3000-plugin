# Soundcheck

Run an ordered set of presets through the desktop TONE3000 processor. Soundcheck keeps a synthetic note playing while each new rig loads, then reports where to listen for gaps, clicks or large changes in level. It opens no audio device and does not play sound through the speakers.

## Run a rehearsal

Configure a desktop Release build as for the plug-in. Run these commands from the repository root. With a multi-configuration generator, look in the additional Release subdirectory. Windows builds use Soundcheck.exe.

```sh
cmake --build build --config Release --target Soundcheck
build/tools/soundcheck/Soundcheck --self-test
build/tools/soundcheck/Soundcheck --block 128 "resources/factory-presets/Ampeg Bass Drive.t3kpreset" "resources/factory-presets/Bogner Fullstack.t3kpreset" "resources/factory-presets/Ampeg Bass Drive.t3kpreset"
```

The self-test intentionally reports three rejected cues. It checks the meters, Live slot order, two real switches and the unchanged first preset. Timing warnings depend on machine load and do not fail the self-test.

Pass 1 to 128 local files in playing order. Repeats keep their positions. The optional block size is 32, 64, 128 (default), 256 or 512 frames. Use current presets up to 64 MiB with at most 64 blocks, embedded 48 kHz A2 models (single or Lite + Full) and mono or stereo WAV impulses. The check includes parked lanes. Save again after all models have loaded if an embedded model is missing. External plug-ins, Dynamic Amp and additional effects are unsupported.

Soundcheck reads the originals and stages private playback copies in temporary storage. It removes artwork, download URLs and unselected captures from these copies. It uses default machine settings, leaves the preset library alone and does not fetch models. Temporary copies are removed on normal exit.

## Optional Live setlist

If you have the JSON array stored by Live under `t3k.live.setlists`, save a copy as `sets.json`. For example, a set with two entries looks like this.

```json
[{"name":"Friday","slots":[{"id":"user:abc","name":"Clean"},{"id":"factory:def","name":"Lead"}]}]
```

```sh
Soundcheck --live sets.json Friday "./Presets"
```

Use the actual IDs from Live. Soundcheck matches preset headers directly in the supplied directory for user presets and its Factory subdirectory for factory presets. Missing or ambiguous IDs stay in the report. It does not search installed system libraries or read Live preferences automatically.

## Interpret the report

Each numbered cue shows the previous successfully played cue. A missing or invalid file is skipped, so check the displayed **from** position before interpreting a transition. A processor load failure breaks the sequence and the next valid cue starts a new measurement.

- **Ready** approximates the time from the load request to observing the requested ID, loaded models and released fade. The message loop checks about every 10 ms. **Mute** is the processor's own reported hold duration. The previous rig can keep playing while the new models load.
- **Quiet** is the longest stretch below −80 dBFS on both channels. At 20 ms it flags a possible dropout. An intentional mute or gate can also trigger it.
- **Clips** counts frames reaching full scale on either channel. A **sample jump** flags a transition step of at least 0.25 on either channel, more than 25% above the largest step in both settled sounds. A consistently distorted tone alone should not trigger it. Clip counts still include the settled tone. A **level jump** is a change of at least 6 dB in stereo RMS between settled cues.
- **Over budget** counts timed processBlock calls taking longer than the block duration. For example, 128 frames at 48 kHz allow 2.67 ms. The timer excludes signal generation, analysis and waiting between callbacks.

The input is a continuous 250 Hz sine at 0.2 peak on both channels. Each switch is measured from the request through at least 250 ms of settling and 125 ms of level measurement. The first cue excludes startup settling. This is a desktop simulation with ordinary thread scheduling. It cannot verify your driver, interface, live playing dynamics or hardware dropouts. Repeat flagged transitions with your instrument and stage equipment.

Exit codes are 0 for no issues, 1 for an error and 2 for warnings only.
