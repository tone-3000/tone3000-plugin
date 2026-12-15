# Loudness match

Use the same phrase and playing intensity to compare a clean and a driven
rig. A louder output can otherwise make one sound better simply because it
is louder. The [quick start](../../README.md#loudness-match) covers the controls.

## Which gain changes?

NAM normalization uses capture metadata. Input calibration and block In
Gain affect what drives a model. Auto Balance adjusts the left and right
chains relative to one another. Match measures the final signal, including
the IR, global EQ and Output, and adjusts one trim after the nonlinear
stages. This preserves the drive, harmonic content and dynamics of the rig.

The Match knob supports manual adjustment, typing a value, Alt/Option-click
to reset and host automation. Power bypasses just the trim. Hold the knob
on touch screens to open the deck. A disabled knob accepts a secondary
click, or use Shift+F10 on a control in the group. **REF** replaces the
reference with the loudness you currently hear.

## Measuring a phrase

`LoudnessMatch` in [the processor](../src/LoudnessMatch.cpp) uses K-weighting
and the gating method from [ITU-R BS.1770](https://www.itu.int/rec/R-REC-BS.1770/en).
It calculates mean square energy in 400 ms windows spaced 100 ms apart.
An absolute gate at −70 LUFS rejects very quiet windows. A second pass
excludes energy more than 10 LU below the mean of the accepted windows.
The meter uses the host sample rate. The tests include a stereo reference
tone at 44.1, 48 and 96 kHz.

Two choices adapt the reading to guitar and bass:

* A mono signal counts as two identical channels. This keeps a reference
  consistent between a mono track and its duplicated stereo output.
* The meter checks the selected instrument input before gain and gate.
  Input peaks at about −50 dBFS or higher keep a 400 ms hold active.
  Each part of a window must contain playing or fall within the hold.
  This helps reject idle amp noise. A noisy DI can still trigger it.
  A quiet DI may need more gain at the interface.

The meter collects 30 eligible windows, about 3.3 seconds of continuous
playing. It times out after 20 seconds of audio. The peak tracker includes
rests, so a delayed IR reflection within the measurement still counts
towards headroom. The tap removes the current Match gain when calculating
the required trim. A window restarts while the output gain moves.

Leave the rig and controls alone until the message appears. The processor
refuses to start during model loads, staged switches or offline renders.
[The result handler](../src/ProcessorMatch.cpp) checks the rig revision and
parameters again before applying a result. A rig restore, closing the editor
or an offline bounce cancels the measurement.

## Peak headroom and transitions

The requested gain is reference LUFS minus the measured LUFS. The processor
caps it at the gain that puts the highest **measured sample** at −1 dBFS
and clamps the result to ±24 dB. **Limited** shows the remaining difference.
If even full attenuation cannot meet the ceiling, lower Output. Watch the
output meter after changing tones or playing harder. The trim stays fixed
until adjusted, bypassed, loaded or measured again. Inter-sample peaks and
future attacks can exceed the measured maximum. There is no continuous
limiter or gain riding.

Output and Match share the existing 20 ms gain smoother. For instance, a
preset at −24 dB Output and +24 dB Match and a preset at 0 dB on both
controls each have unity gain. Ramping the controls independently can
produce a large intermediate boost. Ramping their product keeps unity
throughout. The processor snaps that product to its target while the
chain-edit mute holds a preset or state splice silent. A callback reads
the mute before refreshing the parameter cache.

## A/B and persistence

A and B hold snapshots of the rig. The first switch copies A. Later
switches stage the destination engines while the current sound continues,
reuse compatible blocks and use the normal short preset fade. Selecting the
original slot before preparation finishes cancels the switch. Saving a
changed outgoing slot uses the muted splice. Unchanged slots reuse their
stored models. The first copy and staging can copy model bytes under the
chain lock. Large rigs may take longer. Slot capture skips artwork I/O.

* `matchEnabled` and `matchTrim` are host parameters saved in projects and
  presets. Older rigs start with Match off at 0 dB. A project with Match
  enabled uses state schema 2 so an older reader cannot silently drop a
  level cut. Preset files keep their format. Turn down monitoring before
  opening a matched preset on a version without Match.
* The reference is saved in the project and as a default for new instances
  in `preferences.settings`. A project without one retains the instance
  reference. Presets leave it alone. Accepted values range from −70 to +12 LUFS.
* A/B slots are temporary. Restoring a project clears them.

The [DSP tests](../../test/src/loudness_match_tests.cpp) exercise the meter,
gain decisions, load and comparison paths. The Loudness match suite in
[UiTestbed](../ui/testbed/SelfTests.cpp) covers controls and status messages.
