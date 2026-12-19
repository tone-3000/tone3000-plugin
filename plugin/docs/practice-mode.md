# Practice Mode

Practice Mode is available in the Windows, macOS and Linux standalone apps. In Settings, open **Plugin Settings**, turn on **Practice Mode**, then close Settings. The strip stays below the live rig. Only this preference persists. Hosted plugins and iOS have no switch or player.

## Play along

1. Choose **Load** and select local mono or stereo WAV or AIFF audio. The picker also offers MP3 if the build has an MP3 reader. Nothing is uploaded.
2. Select **Play**. Click or drag on the waveform to seek. With the waveform focused, Left and Right move one second, Shift moves a tenth and Home returns to the start.
3. Seek to each endpoint and press **A** and **B**, then **Loop**. Times refer to the original recording. The shortest passage is 250 ms. Turn off Loop to seek outside the passage.
4. Use **Speed** for 50 to 100 percent in five-point steps. **Key** changes the track by up to 12 semitones either way. The live instrument keeps its own pitch settings.
5. **Train +5%** enables looping and adds five percentage points on each repeat up to 100 percent. At full speed it starts at 75 percent. Select a lower speed first to start there instead. Turn off Train to hold the current speed.
6. **Track** sets the backing level. It starts at 50 percent. Input and rig controls affect only the instrument. Output, tuner mute and the output meters apply to the combined mix. Watch the meters and leave headroom.
7. **Reduce** cycles through a bass cut, a centre guitar-range cut and off. These filters also affect other instruments in those frequencies. They cannot isolate stems or remove a hard-panned guitar.

## Record

Choose **Record WAV** and a new filename. Recording begins when the button shows **Stop** and a running clock. Start or pause the track separately. The live rig can also be recorded alone. Press **Stop** to finish the 24-bit stereo WAV at the device rate. A mono output is duplicated across channels. The take contains the monitored mix, including mutes. Peaks above full scale clip in the file.

Existing files are refused. Recording writes to a new `T3K-xxxxxxxxxxxx.wav` file next to the destination and closes the header before publishing the take. Wait for the saved message before opening it. If another program creates your chosen filename during recording or the volume does not support hard links, the finished WAV stays in the same folder under the name shown in the strip. You can rename it after recording. Changing devices, closing the editor or turning the feature off ends the take. A full record queue or the 300-million-frame cap stops recording early and saves the available audio. A disk write error can prevent saving.

## Limits and checks

- The decoder accepts 8 to 192 kHz and 0.25 seconds to 24 million source frames, about 8 minutes 20 seconds at 48 kHz. Decoded stereo audio takes up to 192 MB. Loading another file replaces the current track. Loading is unavailable while recording.
- A worker renders up to 320 ms ahead using stereo waveform-similarity overlap-add and windowed sinc resampling. Extreme settings can smear attacks or introduce modulation. Seeking and changing settings discard queued audio. At a loop boundary the backing briefly fades out and in. Worker starvation can briefly silence the track. Audio callbacks never wait for the worker.
- The DSP suite filter is `Practice*`. For the UI suite set `T3K_UI_TEST_FILTER=Practice` and run `UiTestbed --selftest`. The capture filter `UiTestbed --capture out practice-` selects `practice-before`, `practice-settings`, `practice-empty` and `practice-loop`. All use the same standalone fixture. The loop screenshot uses a synthetic WAV and a fixed playhead without a device callback.
- For a live check, play a known recording alongside an instrument. Verify that speed, key and reduction leave the rig unchanged, then record several repeats. Check the saved file in a second player and compare its timing, pitch, mutes and channel balance with monitoring. Repeat with a mono output and a device-rate change.
