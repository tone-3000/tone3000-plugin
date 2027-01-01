# Find a pedal and amp from a recording

Open **Search by Audio** in the tone browser. For an ordinary search, pick
a short recording and choose **Search**. The defaults are **Full mix** and
**Tones**. You still get individual matches and choose what to load.

## Focus on an instrument

Open **Advanced** before choosing the file. Select **Bass** or **Guitar**
for a busy mix. Use the clearest 2 to 30 seconds you have. A short passage
without drums or vocals usually works best. Leave **Full mix** on for an
isolated track.

The focus runs locally. It uses sustained harmonics and stereo information
to reduce other sounds. Overlapping instruments can still bleed through.
This is an estimate, so try the full mix when the focused sound is thin.

The usual online search still needs an upload. Picking a file prepares
and uploads the selected clip as a mono 48 kHz WAV. Changing focus prepares
a new version from the original recording. It cannot undo an earlier
upload. Choose the instrument first if you only want the focused clip sent.
Use a recording you have permission to share.

## Build a starting rig

1. In **Advanced**, choose **Whole rig**. Choose **Best** to start with the
   top suggestion or **Compare** to see up to three alternatives.
2. Select your clip and choose **Search**. Review the pedal and amp with
   cabinet in signal order. **Back** keeps the clip for another search.
3. Choose **Apply rig** to replace the current chain with the selected mono
   rig. This also replaces any parallel lanes. Save a rig you want to keep
   before switching. **Undo** brings it back in one step.
4. Play through the new rig and adjust the gains. Save the result as a
   preset to keep it. The saved model data travels with ordinary preset
   exports.

## How suggestions work

Two searches use the same audio embedding, one for pedals and one for
amp and cabinet captures. The app combines the returned NAM matches by
rank, giving a small preference to matching instrument tags. A tie favours
the higher-ranked amp. It removes duplicate pairs. The app does not
render or score every possible chain, and the top suggestion cannot
guarantee the original equipment or sound.

Only the chosen pair is resolved and prepared for playback. The app
uses the first model of each capture. You need an internet connection
and access to those models. If either fails, the rig changes in the
meantime or a model has an incompatible sample rate, the current sound
stays in place. Try a different pair or switch back to **Tones**.
