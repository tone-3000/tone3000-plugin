# Memory use of dual-tier A2 captures

Choose **Lite** or **Full** as usual. For a standard 48 kHz A2 capture that contains both, TONE3000 keeps the weights needed to switch either way. Only the selected tier keeps a history of recent audio. Each channel and oversampling phase still has its own history.

## What changes during playback

Moving within a tier keeps every sample of history. Crossing the capture's own boundary selects Full at the boundary, as in NeuralAmpModelerCore. When a playing preset reuses a model at a different size, the staging worker prewarms the new tier while the old one keeps playing. A manual size change also prepares before the short switch fade. Undo and stopped playback can build synchronously. The new bank is ready before the old one is released, so both exist briefly during the edit. Switching tiers requires extra temporary memory and initialization time. If allocation fails, the live engine keeps its last complete bank.

A background load that finishes on the wrong tier goes back to the loader with the cached capture. The audio callback never builds or selects a bank. The model file, preset format, normalization and container calibration stay the same. Single models, alternate layouts and other sample rates keep using the regular Core loader.

## Measured memory

The table shows live C++ allocation payloads in bytes for one model bank on Windows x64, including its weight storage. One slot is one voice at one oversampling phase. Two voices at 8× use 16 slots.

| Slots | Before | Lite | Full |
| ---: | ---: | ---: | ---: |
| 1 | 692,388 | 237,582 | 567,082 |
| 4 | 2,769,552 | 781,578 | 2,099,578 |
| 16 | 11,078,208 | 2,957,562 | 8,229,562 |

These figures exclude the rest of the plug-in, host, allocator overhead and temporary allocations. They measure steady-state model storage. The standalone comparison used the same SIMD implementation for both banks, with 48 kHz audio and the three A2 fixtures in `test/files`. Across 3,969 process calls, 3,461,850 samples matched bit for bit and the compact DSP made zero calls to C++ allocation operators.

## Verification

Run `DspTests --gtest_filter=NamTierTest.*` for the two-voice comparison, history sizes, input and output calibration, malformed inactive model, fallback and undo checks. To verify the storage figures separately, compare a bank of Core containers loaded with `nam::get_dsp` against `NamTiers::read` and `make` on the same JSON. Count live bytes after prewarming and excluding the input JSON. The compact bank also retains 56,068 bytes of original weights for both tiers, counted once in every Lite and Full figure above.
