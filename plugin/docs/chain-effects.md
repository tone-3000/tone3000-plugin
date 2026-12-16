# T3K FX in the signal chain

Use **Delay** for distinct echoes and **Flanger** for a short moving delay that sweeps through the dry signal. Both run locally. Neither needs a tone, model file, account or network connection.

## Try both sounds with one amp

1. Open **Plugin Settings → Display** and turn on **Show T3K FX**. It starts off. This setting only changes the add menu.
2. Click the **+** at the position you want. Choose **Delay** under **T3K FX**. Play two short notes, then leave some space.
3. Drag Delay across the amp and play the same notes. A delay before a driven amp feeds the repeats and the next attack through the same distortion. After the amp, you hear copies of the sound it already made.
4. Open the Delay tile to adjust **Time**, **Feedback** or **Mix**. Use the tile's power button to compare. For a rhythmic repeat at 120 BPM, try 375 ms for a dotted eighth or 500 ms for a quarter note.
5. Add **Flanger** in another slot. Start with a low mix. Turn up Depth for a wider sweep or try negative Feedback for a different resonant colour.

```mermaid
flowchart LR
  subgraph pre["Delay before the amp"]
    direction LR
    A[In] --> B[Delay] --> C[NAM] --> D[Cab IR]
  end
  subgraph post["Delay after the amp"]
    direction LR
    E[In] --> F[NAM] --> G[Delay] --> H[Cab IR]
  end
```

Hiding **Show T3K FX** leaves existing tiles visible and editable. To remove an effect from the sound, turn off its power or remove the block. The ordinary editor and empty slots keep the same layout.

## Controls

| Block | Control | Range | Starting point |
| --- | --- | --- | --- |
| Delay | Time | 10–2,000 ms | 375 ms |
| Delay | Feedback | 0–90% | 35% |
| Delay | Mix | 0–100% | 25% |
| Flanger | Rate | 0.05–5 Hz | 0.25 Hz |
| Flanger | Depth | 0–100% | 50% |
| Flanger | Feedback | −90–90% | 25% |
| Flanger | Mix | 0–100% | 35% |

**Time** is in milliseconds. There is no tempo lock. **Rate** sets sweep speed. **Depth** sets the excursion around a 3 ms centre, up to 2.5 ms either way. **Feedback** recirculates part of the wet signal. High settings ring longer. **Mix** controls the dry and wet shares. At 100% wet a single delay with zero feedback plays only the delayed note.

Each block also uses the existing In, Out, six-band EQ, meters and power controls. In drives the wet path. EQ can run before or after the effect. Out changes the level of the combined sound. Lower Out if the next stage is being driven too hard.

## Routing, copies and pedals

- Drag an effect like any other block. Use a shared head for a repeat that feeds both branches, either side for one path, or a shared tail for the sound after the merge.
- Copy and paste or duplicate a block for a second independent effect. Settings copy, recorded audio does not. Try a short delay on the left and a longer one on the right.
- In **MIDI Mapping**, learn the **Block N Power** target for the desired path. The mapping follows the position, so check it after reordering. Shared blocks count in signal order. The effect knobs are per-block settings, outside the global host parameter list.
- Power fades to bypass and clears the repeats. Moves and rig recalls also clear old audio. Play the new path after the edit. Auto-align skips the echoes and sweep while measuring the direct path. The EQ and gain controls stay in the circuit.

## Presets and older versions

Save the rig as usual. Presets, DAW state and undo keep the order, controls, EQ and power. Loading the rig works even with the menu hidden. No delay-line audio or model cache is saved for effects.

Existing rigs with no FX keep their signal path. Older builds see an effect as an empty slot and play the remaining rig. **Keep the original file** when opening a new rig in an older build. Resaving it there loses the effects.

## Processing notes

- The chain runs at 48 kHz times the existing oversampling factor. The effects add no host latency. The delayed wet signal is intentional. Left and right have independent histories with a shared Flanger phase.
- Each effect allocates two circular buffers during preparation. At 1× a Delay uses about 750 KiB of sample storage, at 16× about 11.7 MiB. Flanger allocates only its much shorter history. Duplicates cost the same as the original.
- Delay changes crossfade between read taps. Feedback, sweep rate and depth are smoothed. A bypass or reset invalidates history in constant time. A host that simply stops sending callbacks without signalling a reset or bypass cannot be detected this way.
- The host tail estimate counts active repeats down to −80 dB and includes the existing IR and DC allowance. It conservatively sums both branches. A 2 s delay at 90% feedback can add 178 s to an offline render. Reduce feedback if you need a shorter bounce.
- The processor tests compare both orders against independently mixed references through the bundled NAM test amp. They also cover preset and project recall, power, MIDI, stereo routing and changes between callbacks. The native editor tests are in the **Chain effects** group.
