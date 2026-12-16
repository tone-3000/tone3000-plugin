# Smart Noise Gate

Smart Noise Gate suggests a starting threshold for the existing gate. It
measures noise at your usual playing gain. The measurement leaves the audio
and all gate controls alone until you choose **Apply**.

1. In **Plugin Settings**, turn on **Advanced Tools** and then **Show Smart
   Noise Gate**. Both default to off. If the Gate group is hidden, enable
   **Show Gate** too. None of these switches enables audio processing.
2. Select the input you play through. Keep the instrument plugged in with its
   volume at the playing position. In a DAW, monitor the live input and stop
   any other audio feeding this track.
3. Right-click **Gate** to open its panel. You can also use Shift+F10 with
   the control focused or touch and hold the knob on a touch screen.
4. Mute the strings with your hand. Choose **Learn** and stay still for three
   seconds while the progress indicator advances.
5. Review the measured noise floor and suggested threshold. **Apply** sets
   only the Gate threshold. **Cancel**, Escape or closing the panel discards
   the measurement. Turning off either switch also discards a pending
   measurement and leaves any previously applied threshold in place.

If Gate was off, switch it on to hear the result. Play a few soft notes and
listen to their tails. Lower the threshold if notes disappear early. Raise it
slightly if idle noise still gets through. Release, Hold and Range retain
their settings.

## What Learn measures

The measurement follows input selection and folding. It accounts for the
Input gain and samples the level before Gate, including levels below the
main meter's −60 dBFS display floor. It works with Gate on or off.

Learn splits three seconds into 30 windows of about 100 ms each. Each window
uses the louder channel's RMS level after subtracting the channel's mean to
exclude DC. The displayed floor is the 90th percentile of those levels,
rounded to the nearest dB. The recommendation adds 9 dB, covering the gate's
5 dB opening and closing difference with 4 dB left for peaks. For example,
a floor of −70 dBFS gives a threshold of −61 dB.

This is a broadband estimate. The gate itself uses a filtered detector, so
hum or high-frequency hiss can make the suggestion higher than necessary.
Learn cannot distinguish steady playing from steady background noise. It
stores only level statistics and saves no recording.

## When to try again

- **Input clipped** means a selected sample reached full scale before or
  after Input gain. Check the interface gain as well as the Input knob.
- **No measurable noise** means silence, DC or a floor below −109 dBFS.
  Check monitoring. A very quiet rig may already need little gating.
- **Input level varied** can indicate a dropout, a short transient or an
  input change. Keep the strings still and repeat the measurement.
- **Input too loud** means the rounded floor exceeded −35 dBFS. Check for
  a playing track, excessive gain or feedback.
- **Audio timed out** means three seconds of audio had not arrived within
  five seconds. Check whether the host is processing the track. For
  **Invalid audio**, check the device and signal path.
- Restarting audio invalidates both an active measurement and a suggestion
  waiting for **Apply**. Measure again after a restart, a change to the
  input settings or an edit to the threshold.
