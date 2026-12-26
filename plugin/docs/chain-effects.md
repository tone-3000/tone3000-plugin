# Effects

Add a delay before an amp to make the repeats drive it, or move the same delay after the amp to repeat the distorted sound. You can try both orders without a DAW or a download.

## Hear the difference

1. Open **Plugin Settings → Display** and enable **Show Effects**. It starts off.
2. In your rig, choose an empty **+**. On **Select tone**, open **Effects** and pick **Delay**. The menu also works offline and when signed out.
3. Play a short phrase. Drag Delay across the amp and play the phrase again. Use the tile's power switch to compare. For a single slap, try **95 ms**, **Feedback 0%** and **Mix 15%**.
4. Open the tile for the main controls. Choose **Advanced** to fine-tune the sound. Switch back to see the basic controls again. Both pages edit the same effect.
5. Save the rig as a preset. Turning off **Show Effects** hides the menu. Blocks already in the rig keep playing and remain editable.

In the picker, use **Left/Right** to change categories, **Up/Down** or **Tab** to move between effects, **Enter** to add and **Escape** to return to the browser. The menu is available when adding a block. Swapping the model in an existing tone leaves it a tone.

```mermaid
flowchart LR
  subgraph pre["Drive the amp with the repeats"]
    direction LR
    A[Guitar] --> B[Delay] --> C[NAM] --> D[Cab IR]
  end
  subgraph post["Repeat the amplified sound"]
    direction LR
    E[Guitar] --> F[NAM] --> G[Delay] --> H[Cab IR]
  end
```

**In** drives the effect. **Mix** blends its return with the dry input. **Out** changes the combined level. Use the existing six-band **EQ** before or after processing. Watch the output meter, especially with resonant filters, multiple voices or strong feedback. Reducing **Out** on one block changes how hard it drives the next one.

## Time

| Effect | Start here | Advanced |
| --- | --- | --- |
| **Delay** | **Time** sets the spacing from 10 to 2,000 ms. **Feedback** returns 0–90% for more repeats. **Sync** selects a beat division. Defaults to 375 ms, 35% feedback and 25% mix. | **Host** and **Tempo** set the clock. **Low cut** and **High cut** thin or darken repeats. **Bounce** moves them between sides. **Duck** brings the repeats down as you play and back up between notes. |
| **Tape Echo** | Same timing and feedback controls, with a warmer return. Starts at 30% mix. | **Host**, **Tempo**, **Low cut** and **High cut** work as in Delay. **Drive** softens peaks. **Flutter** introduces slow drift and faster pitch movement. |
| **Reverb** | **Decay** sets a nominal 0.3–12 s decay time. **Size** changes reflection spacing. Lower **Damping** in Hz for a darker tail. Starts at 2.4 s and 25% mix. | **Pre-delay** leaves 0–200 ms before the room response. **Width** narrows the stereo return. **Low cut** keeps bass out of the room. |

### Playing to tempo

Choose **1/16**, **1/8 T**, **1/8**, **1/8 D**, **1/4**, **1/4 D** or **1/2**. T means triplet and D means dotted. At 120 BPM a dotted eighth lasts 375 ms and a quarter lasts 500 ms. **Sync** replaces the manual Time control while active. Set it to **Off** to recover the previous time.

With **Host** on, the block uses the DAW tempo when available. The saved **Tempo** (40–240 BPM, initially 120) takes over in standalone, without a host tempo or with **Host** off. Sync sets the time between repeats. It does not wait for transport or quantise your playing. Long divisions stop at 2 seconds. Tap changes crossfade over 25 ms.

Try **Bounce 100%** after the amp with a centred guitar and a stereo output. The first repeat starts on the left and the following ones alternate. A hard-panned source starts on its original side. Leave some headroom. Steering a centred return fully to one side can raise that side by 6 dB.

## Modulation

**Rate** is cycles per second. **Depth** sets how far the sound moves. For stereo movement increase **Phase** to offset the right side by up to 180°. Feedback on Chorus, Flanger and Phaser can go from −90% to +90%. Negative values reverse the returning signal's polarity.

| Effect | Start here | Advanced |
| --- | --- | --- |
| **Chorus** | Two moving copies per side. Try slow **Rate**, light **Depth** and a little **Feedback** to widen chords. | Set the centre **Delay** to 8–30 ms. Adjust **Phase**, **Low cut** and **High cut**. |
| **Flanger** | **Rate** covers 0.05–5 Hz. Increase **Depth** to widen the sweep. Try both signs of **Feedback**. Starts at 0.25 Hz, 50% depth, 25% feedback and 35% mix. | Shorten **Delay** (0.5–10 ms, initially 3 ms) to raise the comb notches. **Phase** offsets the sweep. **Low cut** and **High cut** shape the moving signal. |
| **Phaser** | Mix the swept all-pass signal with dry sound to hear the notches. Adjust **Rate**, **Depth** and **Feedback**. | Set **Centre** from 150 to 4,000 Hz, adjust **Phase** and choose 2, 4, 6 or 8 **Stages**. More stages create more notches. |
| **Tremolo** | **Rate** sets the pulse. **Depth** controls how far the level falls. | Move **Shape** from a smooth wave towards a square pulse. At 180° **Phase** the two sides pulse in opposition. |
| **Rotary** | **Speed** controls the horn. The bass drum turns more slowly. **Depth** controls motion and **Balance** blends the two. | **Split** sets the crossover (300–1,500 Hz). **Phase** sets the stereo offset. **Ramp** sets acceleration and braking (0.1–5 s). |

The wet-path **Low cut** is off at 0 Hz and **High cut** is off at 20 kHz. A flanger sweep narrows at short centre times to keep the read tap behind the write head.

## Pitch & Tracking

| Effect | Start here | Advanced |
| --- | --- | --- |
| **Octaver** | **Octave** selects −2 through +2. **Upper** adds a voice one octave up. At +1 both voices play the same pitch, so watch the level. | Set **Fine** in cents and adjust **Window** for the material. |
| **Harmonizer** | Set **Voice 1** and **Voice 2** to fixed intervals from −24 to +24 semitones. **Blend** moves between them. Start at 50% to hear both. Mix controls the original note. | **Fine** offsets both intervals by up to a semitone. **Window** controls the analysis length. The intervals stay fixed when you change key. |
| **Pitch Pedal** | Move **Pedal** from **Heel** to **Toe**. Each end spans ±24 semitones. Starts at unison and bends up an octave. | **Glide** smooths moves over 5–200 ms. Set **Window** as for the other pitch effects. |
| **Envelope Filter** | Set the resting **Cutoff** (60–4,000 Hz). **Sensitivity** follows your picking strength. **Range** moves the filter up or down by up to four octaves. | **Resonance** emphasizes the moving cutoff. **Attack** (0.5–100 ms) and **Release** (10–1,200 ms) control how fast it follows your playing. |

Pitch voices use overlapping, waveform-matched taps. Try a short **Window** for sharp attacks or a longer one for low notes (20–100 ms). The shifted sound can lag behind the dry signal and complex chords can smear. Start at 50 ms. For a bass line with a responsive filter, try Envelope Filter before distortion.

### Pedals and routing

- In **MIDI Mapping**, learn **Block N Power** for a footswitch. For a Pitch Pedal, select its position and move a continuous MIDI CC pedal. Values 0 and 127 reach heel and toe. The last CC per position in an audio block wins. A sweep does not fill the undo history.
- Mappings follow positions along each path, including the shared head and tail. Check them after a move. The editor offers Power for the first 12 positions and expression wherever a Pitch Pedal occupies one of the first 64. Block settings stay in the rig. They add no global automation parameters.
- Drag, duplicate or paste like other blocks. Try one delay before a branch, a different effect in each lane, or a room after the merge. Each copy starts with empty history.
- In a branched stereo rig the shared head and each parallel lane carry one channel. Use the shared tail for a stereo return. A single-voice amp after an effect receives both sides summed at half gain per side. Post-chain Spread fades to the centre of a stereo effect return. A fully wet mono amp ends that return, so a stereo cabinet after the amp keeps its usual left-channel feed into Spread.
- **Dual Mono** keeps two players independent. Each side has its own pitch analysis, room and duck detector. Bounce and stereo phase offsets are inactive. Dual Mono requires stereo input and output. With a single output and a single chain, the two input channels are averaged before processing.

## Saving and host behaviour

Presets, DAW sessions and undo store settings, power, EQ and order. The audio in delay lines stays out of the file. The saved block uses an insert with an effect type, so older versions open the position as an empty slot. **Keep the original file** when using an older version. Resaving there loses the effects.

Power fades to bypass and clears the effect history once silent. Chain edits and recalls can cut tails. Host reset and bypass callbacks, a fully muted tuner and the alignment measurement clear the histories. Auto-align measures the direct path with the block gains and EQ. A host that stops sending audio without a reset or bypass callback can leave history in memory.

### CPU and memory

Start with **Oversampling** off (48 kHz inside the chain). **Plugin Settings → Audio processing** offers 2×, 4× and 8×. These rates apply to the whole chain. Check the CPU meter with your busiest preset before playing live. The effects add no reported host latency. Delay and pitch taps intentionally shift the timing of the wet signal.

Each Delay reserves space for two seconds of stereo audio, even when set to a short slapback. These figures cover the sample history alone. Each copy needs its own buffer.

| Oversampling | Chain rate | History per Delay |
| --- | ---: | ---: |
| Off | 48 kHz | 750 KiB |
| 2× | 96 kHz | 1.46 MiB |
| 4× | 192 kHz | 2.93 MiB |
| 8× | 384 kHz | 5.86 MiB |

Reverb and the three pitch effects prepare a second engine so Dual Mono can keep two players independent without allocating memory during playback.

### Render length

The host tail estimate sums enabled effects conservatively, including parallel paths. It counts repeats down to −80 dB. A 2 s delay with 90% feedback can add 178 s to a bounce. Host sync reserves the longest possible tap because tempo can change. Turn down feedback or disable unused blocks for a shorter render.

## Regression checks

Run the repository's DSP tests and the native UI testbed. The effect suites cover the control catalogue, project and preset round trips, DSP responses, isolation, bypass, sample rates and instrument order through the bundled NAM amp. **Chain effects** and **MIDI mapping commit** cover editing, the offline browser, focus and mapping. For a listening check use the same short, dry phrase before and after the amp, then try a held chord and sweep the pedal back to unison.
