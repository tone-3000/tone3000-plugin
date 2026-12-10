# Audition loop

A looped riff through candidate tones. The player records a few bars of
dry input once, the loop stands in for their hands, and the tone browser
previews captures through it without committing anything to the chain.
Kemper's Profiler (its looper plus the rig browser) is the workflow this
borrows; the TC Electronic Ditto's one switch and the Boss RC series'
arm-on-signal ("Auto Rec") and LED position ring are the control model.

Two parts: the loop (`plugin/include/LoopRecorder.h`) and its button in the
top bar (`plugin/ui/views/LoopButton` over `services/LoopFeed`). The
audition itself is the browser's own (`services/ToneAudition`, the play
button on a tone card); the loop is what plays through it.

## The loop

`LoopRecorder` is header-only and JUCE-free. It sits at the chain input,
after the fold-down and before input gain, so the take is the dry DI and
every downstream stage (gate, meters, chain) sees the loop as if it were
the player. Mono: guitar sources are one channel there.

```
empty --tap--> armed --signal (or tap)--> recording --tap (or max)--> playing
playing --tap--> stopped --tap--> playing                any --clear--> empty
```

- **Arm on signal, with pre-roll.** The take starts on the first sample at
  or above −40 dBFS, and the 5 ms before it come along, so the pick attack
  that triggered the take is in it whole. A tap while armed starts
  recording anyway (a quiet intro).
- **Seam fades.** The tail fades over 10 ms; the head over 2.5 ms, inside
  the pre-roll, so it is done before the attack lands. The Ditto blends
  the tail past the loop point into the head instead; that is the upgrade
  if the dip at the seam is audible on a ringing chord.
- **Replace, don't mix.** While the loop plays the live input is gone:
  auditioning is hands-free, and noodling over the loop would defeat the
  comparison. Play and stop crossfade dry and loop over 10 ms.
- **Cap.** 20 s, allocated in `prepare`, never on the audio thread.

`tap()` / `clear()` from the message thread are counted and consumed at
the next `process()`, so two taps inside one block are two steps; state,
length and position are atomics the UI polls at its tick, like the tuner.
A re-prepare at the same rate keeps the take (hosts re-prepare on a
buffer-size change or a transport start); a rate change empties it.
Runtime state only: nothing about the loop goes into chain state, presets
or DAW state.

Channel 0 carries the loop. It is mirrored into channel 1 whenever the
fold-down left both channels equal (a mono chain, a mono device, Input
L / R); a real stereo source into stereo chains, or an engaged dual mono,
keeps its live right channel.

Pinned by `test/loop/loop_recorder_tests.cpp` (`LoopRecorderTests`, which
builds without JUCE in seconds).

## The loop button

One 28 px button beside the tuner, so it is on every screen, the browser
included. Click is the tap, right-click (touch and hold) clears. The glyph
says the state and a ring around it is the loop position; red for armed
and recording, brand blue for a loop that exists. One Help key per state
is the hint and the screen-reader name. `LoopFeed` polls `getLoopState()`
on the UiClock tick like `TunerFeed` and notifies on change only. The
`main-loop-*` scenarios capture each state over the mock, and the `loop`
self-test pins the walk and the help copy.

Follow-ups: a bare `L` / `Shift+L` with nothing focused, and a MIDI
footswitch for the tap.

## Audition

No code of its own. A card's play button (`ToneAudition`) puts the tone in
the chain without touching history; with the loop playing, that is the
riff heard through each candidate, hands free. Keep and put-back are the
audition's: picking the playing card keeps it as one undo step, stopping
it or closing the browser puts the chain back.

Known limits: a real stereo source into stereo chains feeds the loop to
Left only, and in a DAW a playing loop replaces the track's recorded input
too (the header shows it).
