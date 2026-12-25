# Fit a Dynamic Amp bank from a knob sweep

Start with one A2 Lite model of your amp. Supply recordings or existing A2 captures of the same amp at measured knob settings. This optional CPU tool learns how the amp changes, checks other settings you reserve for validation and exports two to six regular 48 kHz `.nam` files. It runs locally. Playback needs no Python or changes to the A2 engine.

## Try it

Run from the repository root in a Python environment with CPU PyTorch, NumPy, SoundFile and pytest. The example uses synthetic phrases and the existing A2 test fixture.

```sh
python tools/dynamic_amp/test_fit.py example-sweep
python tools/dynamic_amp/fit.py example-sweep/sweep.json example-bank --steps 100 --max-esr 0.05
python -m pytest tools/dynamic_amp -q
```

Open `example-bank` as one local folder in TONE3000. On its NAM card, open **Dynamic Amp**, use **Auto** and check **Gain** at 2, 5 and 8. Choose **Blend** and **Enable**. Leave normalization off to keep the gain differences. Turn Gain to 4, then 5. At 4 the grid mixes two neighbors. At 5 the learned model plays on its own. The usual compatibility checks still run when you enable the bank.

## Fit your own amp

Use the same channel, cab, microphone position and calibration throughout. Choose a representative A2 Lite capture as `base` and enter its original dial values in `base_at`. An A2 container with one Lite tier also works. Record each wet reference with its accompanying dry input or provide another Lite model at that position. Use an independently played phrase at an intermediate setting for `check`. The optimizer never trains on those settings.

Save a JSON manifest next to the files. Paths are relative to the manifest. Each `wet` value can be an aligned WAV or a compatible `.nam` that the tool renders internally.

```json
{
  "base": "Gain 2.nam",
  "base_at": [2],
  "controls": ["Gain"],
  "fit": [
    {"at": [2], "dry": "riff.wav", "wet": "Gain 2.nam"},
    {"at": [8], "dry": "riff.wav", "wet": "Gain 8.nam"}
  ],
  "check": [
    {"at": [4], "dry": "new-phrase.wav", "wet": "measured-4.wav"}
  ],
  "export": [[2], [5], [8]]
}
```

```sh
python tools/dynamic_amp/fit.py sweep.json new-bank
```

- Use mono 48 kHz WAV files with 8,394 to 2,880,000 samples each. Remove recording latency, avoid clipping and match the dry and wet lengths. Keep the original gain differences. File lengths alone cannot establish alignment. Model references must have matching input and output calibration metadata. Check levels yourself when those fields are absent.
- Use a NAM version supported by the bundled Core. It accepts versions 0.5.0 through 0.7.0 and warns on later patches in the 0.7 series. The tool checks the container, each tier and the exported files. The bank retains the Lite tier's original version.
- Pick one or two controls from Gain, Bass, Mid, Treble, Presence, Depth and Master. Use 0–10 values with up to three decimals. Only enter controls you actually measured. A shared amp name alone cannot identify its circuit or a missing control.
- Use 2–12 fit points and 1–12 distinct check points. Reserve at least one interior value for each control. Each setting needs a separate wet reference. A two-control sweep needs all combinations to separate the knobs. For example, take Gain 2 and 8 at each of Bass 3 and 7. Check Gain 5 with Bass 5.
- Export a complete grid across the same range, including the base position. Two to six models fit in one Dynamic Amp bank. The output directory must be new.

## How to read the result

The program prints the error-to-signal energy ratio (ESR) at each measured position. Lower is better. It reloads each exported model before scoring, skips the first 6,346 samples of context, and uses the rectangular Blend weights at fixed positions. This tests the raw models with no additional gain adjustment, drive matching or live smoothing.

Each holdout must improve on the fixed base model. When the grid adds interior points, it must also match or beat blending just its fitted corners within rounding tolerance.

The tool also requires the bank to beat Blend on the original NAM grid (`original_blend_esr`). For example, with original models at Gain 2, 5 and 8, it compares Gain 4 against a mix of one third Gain 2 and two thirds Gain 5. For two controls it blends the surrounding models along both axes. It plays the same held-out DI through every required neighbor. The base counts at its original position. If a required neighbor has only a wet recording, the score and that check are omitted. Missing models outside those neighbors do not affect the comparison.

The default `--max-esr 0.1` applies to every fit and check. If a check fails, the temporary bank is discarded. Check alignment, record more settings or choose a closer base. On success, the bank contains `validation.json` and the model files. Keep the original recordings and verify the sound by ear.

The default 300 steps fit a small conditioner around a frozen 23-layer Lite network. The inputs are knob offsets from the base divided by each measured range, plus their product for a two-knob sweep. The conditioner learns log drive, log output gain and 69 bounded activation bias changes. At the base position all corrections are zero. Each export folds these values into the input projection, input mixins, convolution biases and head scale. Calibration survives. Generated positions carry `metadata.dynamic_amp.estimated`. The fitted changes approximate this specific amp. A sweep alone cannot establish the exact response of an unmeasured setting.

## Reproducible CPU check

The example uses Gain 2 and 8 for fitting. It renders a separate phrase for each position through the same nonlinear Lite fixture with an exponential drive curve and mild output compensation. Gain 4 and 5 are held out. With the commands above on Windows, Python 3.12 and PyTorch 2.7.1, the exported models produced the following ESR values.

| Held-out Gain | Fixed base | Fitted endpoints only | Bank with learned Gain 5 |
|---|---:|---:|---:|
| 4 | 0.037761 | 0.018143 | 0.003985 |
| 5 | 0.078489 | 0.023383 | 0.000034 |

A separate playback check using the portable A2 Lite SIMD engine on all three files and both test phrases differed from the PyTorch renders by at most 0.00000570 in absolute sample value. This synthetic case exercises fitting, interpolation and serialization. A physical amp needs its own holdouts.

The two-control test independently changes drive before saturation and Master level afterward. It fits four corners and exports six models. On a separate phrase at Gain 5 and Master 5, ESR was 0.069667 with the fixed model, 0.026405 with the four fitted corners and 0.000213 with the six-model bank.

The fixed filters limit what the conditioner can reproduce. It cannot infer a physical tone stack from a dial label. In a separate synthetic test with an extra high-pass filter, holdout ESR was 0.03084 and 0.10751 against a 0.01 limit. The tool also rejected an ordinary level sweep because the original NAM Blend already reproduced it almost exactly.
