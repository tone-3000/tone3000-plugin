# Chain routing: branch and merge

How the two chains of a stereo rig share blocks, and how a branch can
split the signal into two frequency bands. Code: `Processor.h` (routing
API and state), `ProcessorChain.cpp` (gestures, lane shaping),
`Processor.cpp` (`processChainStage`), `MergeMixer.h`, `SplitCrossover.h`,
`ChainSnapshotMigration.h`, `plugin/ui/views/gallery/ChainView.*`,
`plugin/ui/views/gallery/SplitPanel.*`. The frequency split has a section
of its own (§9).

## 1. Model

The rig is four lanes of blocks, in signal order:

```
Head ──┬── Left ──┬── Tail
       └── Right ─┘
```

| Lane | Holds | Live when |
|---|---|---|
| `Head` | blocks shared ahead of the chains: they run once and feed both | branched |
| `Left` | the Left chain | always |
| `Right` | the Right chain | stereo mode |
| `Tail` | blocks shared after the chains: both chains run through them | merged |

A **branch** makes the Head live. A **merge** makes the Tail live. The
branch point and the merge point are the boundaries between lanes. They are
not blocks and belong to no chain, so every block and every empty slot is in
exactly one lane, a move is "out of this lane, into that lane at that
index", and no edit moves or removes a routing.

State (`chainMutex`):

```cpp
struct SharedLane {
  bool active{false};
  ChainSide home{ChainSide::Left};  // the chain its blocks came from and return to
  BranchSplit split{BranchSplit::Full};  // the branch's split (§9); the merge keeps Full
};
SharedLane chainBranch;  // lane(Head)
SharedLane chainMerge;   // lane(Tail)
```

`home` affects neither routing nor sound.

### Rules

1. There is at most one branch and one merge. Neither moves: to put one
   somewhere else, remove it and make it again.
2. Routing is made and removed in stereo mode.
3. Not active ⇒ that shared lane is empty.
4. Mono mode plays the Left path through the same rig: Head → Left → Tail.
   Only the Right chain drops out.
5. A branched stereo rig has a mono source. The input mode is forced to a
   single channel while branched; the stereo and dual-mono feeds are not
   offered.
6. `swapChains` swaps Left and Right. The shared lanes stay; their `home`
   flips with the chains.
7. A branch can split the signal into two bands (§9): the lows feed the
   Left chain, the highs the Right, and the bands sum back where the chains
   meet. Not branched ⇒ no split.

### Lane shape

`alignLaneLengths` runs after every structural change.

- The last lane of the rig carries the baseline of free slots
  (`normalizeLaneInserts`, counted against the columns ahead of it): the
  Tail when merged, the chains otherwise.
- The lanes ahead of it (the Head; the chains of a merged rig) hold exactly
  what the user put in them and at least one slot. An empty one is a dry
  path. Nothing is added to or trimmed from them.
- A shared lane found without its routing returns its blocks to `home` (the
  Head to the front, the Tail to the end). A Head holding no tone block
  returns nothing.

## 2. API

```cpp
bool setChainBranch(const juce::String& side, const std::string& afterBlockId);
bool clearChainBranch();
bool setChainMerge(const juce::String& side, const std::string& afterBlockId);
bool clearChainMerge();
bool setChainSplit(const juce::String& mode);  // "full" | "crossover"
bool moveBlockToChain(const std::string& blockId, const juce::String& side, int index);
```

| Call | Effect | Rejected when |
|---|---|---|
| `setChainBranch` | The blocks of chain `side` up to and including the slot become the Head. | mono mode, already branched, not a slot of the Left or Right chain |
| `setChainMerge` | The blocks of chain `side` after the slot become the Tail. Both chains drop their trailing empty slots. | mono mode, already merged, not a slot of the Left or Right chain |
| `clearChainBranch` / `clearChainMerge` | The shared blocks return to `home`. Clearing the branch puts its split back to `full`. | mono mode, not set |
| `setChainSplit` | The branch feeds the chains the whole signal (`full`) or two bands (`crossover`, §9). | mono mode, not branched, an unknown mode, the mode already in force |
| `moveBlockToChain` | Moves a block into `"left"`, `"right"`, `"head"` or `"tail"` at `index`. Works in mono mode between the lanes it plays. | source or target lane not live; an empty slot on an unrouted rig |

Each is a `ChainEditFade` mute-splice and one undo step.

## 3. Audio

`processChainStage`, per callback, at the chain rate:

| Step | Stereo mode | Mono mode |
|---|---|---|
| Head | on channel 0, then copied to channel 1, or split into bands (§9): lows on channel 0, highs on channel 1 | on the whole buffer |
| Chains | Left on channel 0 ∥ Right on channel 1 (`processChainPair`, forked across cores when both have work) | Left on the whole buffer |
| Merge | `MergeMixer` mixes both chains onto the bus (a split rig always, merged or not: `chainsMixed`) | none |
| Tail | on the bus (`rtChainChannels` wide) | on the whole buffer |

An empty or inactive lane is a no-op, so every topology is this one
sequence. With no routing the output is bit-identical to two independent
chains.

**NAM level context.** A NAM followed by another NAM hands off at
calibrated level instead of loudness-normalizing. "Followed" spans lanes:
the Head is followed by the chains and the Tail, each chain by the Tail
(`namFollows`). `getChainState` uses the same context for `irImage`.

**MIDI stomps.** A block-power mapping addresses the Nth tone block of one
side's signal path: the Head, that chain, the Tail. The MIDI map labels a
mapping from the same path (`ChainState::pathBlocks`).

### Merge mixer

`MergeMixer` runs in place on the two chain channels:

1. **Align**: the corrective fractional delay of the `align*` parameters, by
   a `StereoOffset` at the chain rate. Wobble, crossover and diffuse are
   held off: they are width effects for a finished stereo pair, and the Tail
   may still sum the chains.
2. **Mix**: the 2×2 matrix of `imageMatrixGains` on four 20 ms smoothers.

| Bus | When | Law |
|---|---|---|
| Stereo | stereo rig and no loaded, enabled NAM in the Tail | balance × constant-power pan; solo and polarity per chain |
| Mono | a NAM in the Tail, or a mono rig | `½ · balance · solo · polarity` per chain on both channels; pans inert |
| Band sum | a split rig (§9), whatever the bus would be | `1 · balance · solo · polarity` per band on both channels; pans inert |

The merge joins the chains, not the channels: the bus stays as wide as what
follows can use. A NAM is mono by nature, so it gets the sum of both
chains. IRs are not: on a stereo bus a mono IR convolves each side and a
stereo IR runs in true stereo.

- At the default pans the stereo matrix is the identity, exactly, and
  `½(x + x) == x` exactly. A branch merged straight back equals the mono
  chain bit for bit.
- A merge with an empty Tail sounds exactly like the unmerged rig (with the
  Align deck sections off: the mixer holds them off, the image stage runs
  them).
- The bus changes width when a Tail NAM is added, removed, bypassed or
  finishes loading; the gains glide.

Behind a merge the post-chain image stage is the identity: Align, balance,
pan, solo and polarity have acted at the mixer. Auto balance listens at the
mixer input. During an auto-align probe the mixer is skipped so the capture
sees the two chains, and the Tail runs on silence so reverbs ring out.

A routing adds no latency.

## 4. Persistence

`captureChainSnapshot` (presets, DAW state and undo share it):

```
ChainSnapshot  stereoEnabled
               branched, branchSide   only when branched
               branchSplit            only on a split branch ("crossover")
               merged,   mergeSide    only when merged
  HeadChainBlocks                     only when branched
  ChainBlocks                         the Left chain
  RightChainBlocks
  TailChainBlocks                     only when merged
```

`getChainState`:

```
chain, chainRight          the chains (chainRight in stereo mode)
chainHead, branch: {split} only when branched; split = "full" | "crossover"
chainTail, merge: {mono}   only when merged; mono = the bus is summed
activeSide                 "left" | "right" | "head" | "tail"
```

The split's frequency and slope are host parameters (`splitFrequency`,
`splitSlope`): the plugin state's parameter tree and every preset's
parameter list carry them, like the pans.

### Migration

Snapshots written before the Head lane existed store a branch as a tap:
`branchSide` (the tapped "trunk" chain) and `branchAfterBlockId` (the tapped
tone block; empty when unbranched).

`chain_snapshot::migrated` converts them. It is applied wherever a snapshot
enters the processor (`restoreChainSnapshot`, `planStagedEngines`), so
conversion is lazy and in memory: one preset at the moment it is loaded.
Files on disk keep their old shape until the user saves them again. A
snapshot in the current shape passes through uncopied. The shipped factory
presets are kept in the current shape by `PresetTool migrate`, which applies
the same conversion; `factory_preset_tests.cpp` pins it.

| Legacy snapshot | Restores as |
|---|---|
| tap on a tone block of the trunk | branched; the trunk's blocks up to the tap are the Head; `branchSide` is the trunk |
| no tap, or a tap that is not a tone block of the trunk | unbranched |
| mono snapshot, dormant branch on the Left chain | branched (mono plays Head → Left: the same blocks as before) |
| mono snapshot, dormant branch on the Right chain | unbranched (mono never played those blocks) |

A migrated rig plays what the legacy build played, with one exception: a NAM
in the Head takes the calibrated hand-off when a NAM follows in *either*
chain, where the legacy build looked only at the tapped chain.

The split needs no migration: a snapshot without `branchSplit` (every one
written before it existed, and every plain branch since) is the plain
branch, and so is a value this build does not know. DAW state uses schema
2 only for a crossover, so older plugins ignore these sessions instead
of unexpectedly driving both chains with the entire signal. Standalone
preset files use the existing format. Opening a split preset on an older
build plays it as a plain branch.

## 5. UI

### Layout

`ChainView` lays the lanes out left to right in signal order. The chains
are the rows (two in stereo, one in mono). A shared lane sits on the middle
line between the rows. At a branch or merge point the rails meet: one from
the shared lane on the middle line, one from each chain on its row, joined
by a vertical line (`ChainView::Junction`, the same drawing for both points).
The gap at a branch or merge point is twice the gap between two blocks
(`gallery::kJunctionGap`).

Each lane draws its own rail: a plus circle per slot and the lines between
them, behind the tiles, where it shows through a slot vacated mid-drag or a
tile dimmed mid-move. Where a branch or merge point meets a lane's end the
rail runs on to that edge (`GalleryLane::setRailEnds`), so the signal path
is unbroken whatever sits in the end slot. Empty-slot tiles draw the same
rail over themselves; `GalleryLane::railAt` is the one rule for both. A
lane a drag has emptied shows one bare slot, so it keeps its place.

### Gestures

- **Routing menu.** In stereo mode every gap between a tone block of the
  Left or Right chain and the next slot of that chain has a dot. It opens a
  menu of two glyphs, **Branch here** and **Merge here**. A routing the rig
  already has is not offered; a gap with nothing to offer has no dot. The
  hint bar and the accessible names carry the words. The dots stay put
  across state updates that leave their gaps alone, so an open menu and the
  keyboard focus survive them.
- **Junction dots.** By default, click a dot to remove its branch or merge.
- **Branch tools.** Enable **Advanced Routing** in Plugin Settings to
  open a menu from the same white dot at the fork. Choose **Frequency
  split** for the crossover panel (§9), add a tone to either chain,
  swap the chains or remove the branch. **Use one chain** switches to
  Mono and keeps the lower chain and crossover for a return to Stereo.
  The merge dot still removes the merge.
- **Drag.** The target lane is picked by the dragged tile's centre: ahead of
  the branch point the Head, past the merge point the Tail, between them
  the chain whose row it is in.
- **Keyboard.** Left and Right step off a lane's end into the next lane in
  signal order. Where there are two, it is the chain the block was picked
  up in (the Left chain for a block picked up in a shared lane). Up and Down
  cross between the chains, and leave a shared lane for the Left or the
  Right chain.
- **Focus.** Tab visits Head, branch point, Left, Right, merge point and
  Tail in signal order. Creating a routing focuses its dot.
  Removing it returns focus to the routing dot at the original gap.

Routing dots are hidden during a drag and in mono mode.

### The rest of the plate

| Control | Merged, stereo bus | Merged, mono bus | Split (merged or not) |
|---|---|---|---|
| Pans | live | dimmed behind the MONO chip | dimmed behind the MONO chip ("Bands") |
| Solo, Ø, Balance | live, act at the merge | live, act at the merge | live, per band, at the merge point |
| Auto balance | shown | shown | hidden (it would tilt the bands) |
| Align | delay and auto-align live; deck sections dimmed | same | same |
| Output meter | two bars | one bar, unless a stereo IR in the Tail widens it again | one bar, likewise |

Accessible names (`laneName`): lanes "Left chain", "Right chain" ("Chain"
in mono mode; "Left chain, low band" and "Right chain, high band" on a
split rig), "Shared chain before the branch", "Shared chain after the
merge". Dots announce "Routing after <title>", "Remove branch" or "Remove
merge". When the fork has a menu, its name is "Branch tools" and its
description gives the current split settings.
Announcements name the lane whenever more than one is live, mono mode
included.

## 6. Edge cases

| Case | Behaviour |
|---|---|
| Empty Head or Tail | One empty slot. Sounds like the unrouted rig. |
| A chain emptied on a merged rig | Keeps one empty slot: a dry path into the merge. |
| Branch here after a chain's last block | That chain is a dry path beside the other. |
| A merged chain's last block | The merge point follows it, not a slot: no routing dot. To branch there, branch at an earlier gap and move the blocks into the Head. |
| Only IRs in the Tail | Stereo bus; each chain keeps its side. |
| NAM in the Tail added, removed, bypassed, loading | The bus glides between stereo and the sum; `merge.mono` follows. |
| Chains swapped | The chains trade places; shared lanes and routing stay. |
| Stereo mode off | Head → Left → Tail keeps playing; routing dots are hidden. |
| Mono host bus or mono output device | Merge bus is mono. |
| Split, stereo mode off | The Left path plays the whole signal; the split waits for stereo mode. |
| Split, chains swapped | The Left chain still carries the lows, so the blocks trade bands. |
| Split, branch removed | The split goes with it; a new branch starts plain. Undo brings both back. |

## 7. Extending

- **A new shared position** is a new `ChainSide` (with its names in
  `ChainBlock.h`), a `SharedLane`, a step in `processChainStage` and a
  section in `ChainView::layoutColumn`, and the same value in the UI's
  `ChainSide` (`ChainState.h`). Loops over `kChainSides` on both sides
  (snapshots, restore, the chain state, the views) pick it up everywhere
  else.
- **Routing parameters** (a split mode, a merge level) belong on
  `SharedLane` and in the `branch` / `merge` objects of the chain state,
  which are objects for that reason. The split is the first (§9): its mode
  is a `BranchSplit` there; what a host should automate is a parameter.
- **A snapshot format change** adds a case to `chain_snapshot::migrated`
  and a test in `chain_snapshot_migration_tests.cpp`.

## 8. Tests

- `test/src/chain_snapshot_migration_tests.cpp`: the legacy conversion on
  bare trees, and the restore, save and reload path through the processor.
- `test/src/merge_tests.cpp`, `merge_mixer_tests.cpp`, `branch_tests.cpp`,
  `multicore_tests.cpp`: audio identity and equivalence (branch + merge
  equals the mono chain bit for bit, fork equals serial), mixer laws,
  click-free edits.
- `RoutingTests` in the UI testbed self-tests: the menu, both points, focus,
  keyboard moves across lanes, and the mock backend against the rules above.
- The split: `test/src/split_crossover_tests.cpp` (the crossover alone),
  `test/src/split_tests.cpp` (through the processor), the band sum in
  `merge_mixer_tests.cpp`, and `SplitTests` in the UI self-tests.

## 9. Frequency split

A branch can feed the two chains the whole signal (`full`, the default) or
two frequency bands (`crossover`): a two-band Linkwitz-Riley crossover
between the Head and the chains sends the lows to the Left chain and the
highs to the Right. Each chain's blocks then work on their band alone (a
clean amp on the lows, fuzz on the highs), and the bands sum back to one
signal where the chains meet. Still one branch, the same two chains and at
most one merge: the split is a parameter of the branch, not a routing of
its own.

```
Head ──┬── LP ── Left  (lows)  ──┬── Tail
       └── HP ── Right (highs) ──┘
```

### Controls

| What | Where | Range | Saved in |
|---|---|---|---|
| On / off | `SharedLane::split` (`BranchSplit::Full` / `Crossover`), `setChainSplit` | | chain snapshot: undo, presets, DAW state |
| Frequency | `splitFrequency` parameter (AU hint 45) | 40 Hz – 8 kHz, log; 250 Hz | parameter tree, presets |
| Slope | `splitSlope` parameter (AU hint 46) | 12 / 24 / 48 dB/oct; 24 | parameter tree, presets |

The mode is routing, like the branch: a `ChainEditFade` mute-splice and one
undo step, and not automatable (it changes how the chains meet). Frequency
and slope are what a host or a MIDI controller moves: both are automatable
and in the MIDI map's catalog. They act only while the split is on.

### Audio

`SplitCrossover.h`, at the chain rate, on the Head's one signal:

- **Linkwitz-Riley.** Each band is a Butterworth filter squared: both are
  -6 dB at the crossover frequency and their sum is an allpass, so the
  bands sum back flat at every frequency. 12 dB/oct is LR2, whose high band
  leaves inverted (the bands are 180° apart; the usual LR2 convention keeps
  the plain sum flat); 24 (LR4) and 48 (LR8) leave in phase. The high band
  is computed as `allpass − low` from TPT state-variable sections, the
  bilinear image of the analog identity, so `low + high` is the allpass by
  construction.
- **Automation.** The frequency glides per sample (50 ms, multiplicative).
  Jumps over an octave crossfade two fixed cutoffs for 50 ms to avoid
  sweeping the phase through downstream resonances. Slope changes crossfade
  for 30 ms. The latest request is picked up after the fade. While a
  splice holds the output silent (a preset, undo or state restore, any
  routing edit) the split jumps to its parameters instead, so a recalled
  frequency does not sweep across the fade-in, and the merge point snaps
  to its new law when the split turns on or off.
- **IR tails.** On entry to a live split, the two chains can still hold
  the same full-range audio. A delayed reflection could add 6 dB even
  after a long fade. During the routing mute, `resetBandInputs` clears
  the Left and Right IR histories (including reverbs) and their oversampling
  filters without reloading the models. This applies to split power,
  returning from mono mode and restoring a preset, project or undo step.
  Shared Head and Tail histories survive, as do the parallel tails when
  recalling the same split with the same engines.
- **Recombination.** The bands are parts of one signal, so they sum at
  unity (`MergeMixer`, `bands`): `balL·L + balR·R` on both channels, not the
  ½ of two chains fed one signal, and on a stereo bus too: the pans are
  inert. A split rig always mixes at the merge point (`chainsMixed`):
  merged, the Tail runs on the sum; unmerged, the Tail is empty and the
  sum is the output. Balance tilts one band against the other, solo
  isolates a band, Ø flips one, Align delays one.
- **Disabled.** A plain branch, an unbranched rig and mono mode never run
  the crossover and take the code paths they took before the split
  existed. Mono mode plays the Left path with the whole signal.
- **Auto-align** holds the split open for the probe: both chains get the
  whole sweep, so it measures the chains (their delay and polarity), not
  the bands, and Align then corrects the chains' offset before the sum.
  Auto balance is not offered on a split rig: matching the two bands'
  levels would tilt the tone.
- **CPU.** Only the active slope runs (LR2: two one-pole sections; LR4:
  two state-variable sections; LR8: five), on one channel, and only on a
  split rig. During a slope fade the outgoing slope runs too. There is no
  added lookahead or change in the latency reported to the host.

### Phase and timing

At a fixed setting the summed signal has a flat magnitude response and
the phase rotation of an allpass. Group delay varies with frequency and
slope. It peaks at DC for LR2. This can change the shape of transients
and matters when blending with a dry signal outside the plugin.

What the chains do to their band is another matter. The bands only sum
back flat if both chains keep them in time and in phase around the
crossover frequency, where both carry the signal:

- A chain that delays its band (an IR with pre-delay, a capture with
  baked-in latency) combs the overlap region. Align (merged or not, it
  acts at the merge point) delays the other chain to match; auto-align
  measures the offset with the split held open.
- A chain that flips polarity notches the crossover frequency. Ø on that
  chain puts it back; auto-align detects it.
- Amps and cabs shift phase on their own, so a rig whose two chains hold
  different gear does not sum flat around the crossover frequency. That is
  the sound of the rig, not an error: move the frequency, or pick a
  steeper slope to narrow the region where the bands overlap.

### UI

The fork uses the same `RoutingDot` as the gaps between blocks. The display
preference `t3k.branchTools` defaults to off and has no effect on sound.
Enabling it keeps the white dot visible and gives it a menu. A saved split
keeps that menu available until the split is off and the panel closes.
A check beside **Frequency split**, LO above the upper rail and HI below
the lower rail identify an active split.

Enter opens the menu. Use Up or Down to choose an action and Enter to
select it. Adding a tone opens the normal browser on the requested side.
The first empty slot receives the tone. A full chain grows by one.
Swapping exchanges the blocks while LO and HI keep their positions.
Opening **Frequency split** leaves both chains as they are until the
player changes power or a parameter.

The panel follows the image decks: a power button (the mode), the
response preview (both bands' analog prototype on a log axis, the crossover frequency
marked, the 0 dB line their sum lands on), the Frequency knob and the slope
selector. While the split is off the controls behind the power dim and go
inert. The panel is its own focus container: Tab walks power, knob and the
three slope cells; the arrows adjust the knob; Escape closes and hands the
focus back to the button. The button's description and the response's
value say in words what the split does ("Lows below 250 hertz to the Left
chain, highs above to the Right chain, 24 decibels per octave").
