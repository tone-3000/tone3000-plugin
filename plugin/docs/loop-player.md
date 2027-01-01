# Loop Player

Play a phrase once and use both hands to adjust the rig. The player runs in the desktop standalone app. **Plugin Settings → Show Loop Player** adds a loop button beside Input and a record button near Output. It starts off. The controls stay out of hosted plug-ins and mobile builds.

## Record a riff

1. Set the input channel, then choose **Input loop → Record**. The app records the selected input before gain, gate, amps and effects. You can hear the rig while playing.
2. Press **Loop** at the end of the phrase. The loop replaces the live input. Change the amp, move a block or adjust the output while the same performance plays.
3. Press **Stop** to return to live input. **Play** restarts at the beginning. Closing the popover keeps the music going.

A stereo file follows the input channel selection. When the device has one input, the app averages the two channels. Recording stops at 60 seconds. A short fade on both ends softens the join. Keep a little space around the phrase. This is a free-running loop without overdubbing or beat quantization.

## Play a file

With the input slot empty, choose **Open file**. Select a mono or stereo WAV or AIFF, or a type 0 or 1 MIDI file. Press **Play** after loading. The limit is 60 seconds, including silence. Audio files and the device can use different sample rates between 8 and 192 kHz.

The app plays MIDI notes with a simple plucked-string sound. Pitch, velocity, note lengths and the tempo map shape the phrase. All channels use the same sound, including the drum channel. Controllers and program changes in the file cannot change the rig. This player does not host instruments or play a General MIDI arrangement. Use a short part of up to 2 MB. Dense arrangements can exceed the rendering limit.

## Keep the result

- **Input loop → Save WAV** writes the unprocessed recording or the decoded source at the device rate. For MIDI this saves the rendered sound. Keep the original file if you want to edit the notes.
- During playback, choose **Record output loop → Record pass**. The app waits for the next loop boundary, compensates for the processor's reported latency and captures one loop at the output. Let delays settle first. Repeats from earlier passes can be audible. Capture ends at the loop length, without an extra tail.
- Choose **Save WAV** on the output panel. Both saves produce 32-bit floating-point WAV files. Each panel keeps its clip until you confirm **Clear**. Stop input playback before clearing the source.
- Stopping during a pass keeps a partial recording. The tuner, alignment measurement, a device restart or hiding the controls stops playback. A sample-rate change leaves the clips at their original rate. Save the input, clear it and reopen the saved WAV to convert it.

**Save both files before closing the app.** The player keeps audio in memory. Presets and preset backups contain the rig, not the practice recordings. Store your WAVs alongside the preset ZIP to move a session to another computer.

```mermaid
flowchart LR
  A[Selected input] -->|Record| B[Dry loop]
  C[WAV or AIFF] --> B
  D[MIDI notes] --> E[Plucked string] --> B
  A -->|Live| F[Input gain and gate]
  B -->|Play| F
  F --> G[Current rig] --> H[Output]
  H -->|Record pass| I[Processed WAV]
  B -->|Save WAV| J[Source WAV]
```
