# Manual accessibility checks

Automated accessibility regressions are in `SelfTests.cpp` alongside the
other UI self-tests. They check names, roles, keyboard actions, focus
containment and restoration. The dialog suite includes activating an editor
with a dialog already showing. These checks do not establish what NVDA
actually speaks or reproduce REAPER's F6 handoff.

## Dialogs in the installed standalone app and REAPER

From the repository root on Windows, close the application being tested,
then run one of:

```powershell
./script/test-dialogs.ps1 -App Standalone -DialogOnOpen
./script/test-dialogs.ps1 -App REAPER -DialogOnOpen
```

The launcher enables previews only for the new process. Installed binaries
must contain the preview support. The sample update dialog opens each time
a plugin editor is created; its version is `0.0.0-test`, and it cannot
download an update or save reminder choices.

1. In REAPER, add TONE3000 to a track and open its editor. The sample dialog
   appears automatically, before the usual F6 focus handoff.
2. Press F6 to enter the plugin window. Check that NVDA reads the update
   title, version and explanation. In standalone, check the initial speech
   when the window receives focus.
3. Check Tab and Shift+Tab stay within the dialog, Enter activates the
   focused control, and Escape closes it. Check focus returns to an
   appropriate plugin control.
4. Switch away and back while the dialog is open and check focus remains
   usable. If F6 is silent, record what one Tab and NVDA+Tab announce.

For dialogs opened after entering the editor, omit `-DialogOnOpen` and use:

| Shortcut | Sample dialog |
| --- | --- |
| Ctrl+Alt+Shift+U | Update |
| Ctrl+Alt+Shift+O | Offline |
| Ctrl+Alt+Shift+S | Secure connection |

Normal application launches do not enable these previews.

## Controls and tone loading in REAPER

Use a normal REAPER launch, enter the TONE3000 editor with F6, then:

1. Click a power button and adjust a knob by mouse, then by NVDA's value
   controls. A mouse click never takes keyboard focus, so
   the host keeps Space and its shortcuts; Tab (or NVDA's focus) reaches
   the control, after which the arrow keys adjust it without another F6.
2. Open an option menu, then dismiss it. Focus should return to its button.
3. Activate an empty slot. Focus should move into Select Tone. Activate
   Amp Head or Spaces: its checked state and the loading announcement should
   change, then the result count or empty/error message should be spoken.
4. Read each gear filter's accessible description (the gear's definition,
   spoken only; the hint bar shows its own shorter text). These controls
   filter the list; choosing a result loads a tone. Pressing a selected
   filter again clears it.
5. While signed out, choosing a result opens the sign-in prompt. Its button
   exposes the explanation through accessible help and description.

## Toggles and Advanced panels

1. Toggle power, PRE, STEP, Solo and polarity controls. NVDA should report
   their checked state, and NVDA+Tab should identify the control just used.
2. Enable and disable Spread or Align. Focus should move between the
   enable pill and the matching power button when the layout changes,
   with the feature's on/off state announced.
3. Focus Gate, Pitch or the Spread/Align controls and press Shift+F10 or
   the Windows Applications key. The Advanced panel should open. Tab or
   arrows enter its controls; Escape returns to the exact opening control.
4. Repeat with the physical Applications key in REAPER. Automated tests
   verify context-action routing, but the native key-state delivery and
   NVDA's actual speech require this manual pass.

Repeat the dialog checks after changes to dialogs, editor activation or
accessibility announcements. A dialog that opens should be read (title and
message) with focus on the dialog itself; Tab moves to its first button.

## Menu, page and tuner keyboard checks

- Context menus and advanced panels: Up/Down moves between controls;
  Left/Right adjusts a focused slider. Tab/Shift+Tab also moves between
  controls. In text entry fields use Tab/Shift+Tab so arrow keys remain
  available for editing. Enter activates or edits; Escape closes and
  restores focus.
- Tone-results Pages: Up/Right advances, Down/Left goes back, Home/End
  selects first/last. Verify the accessible page value changes.
- Mono/Stereo: activation announces the selected mode and exposes checked
  state.
- Tone results: the original creator description is the card's accessible
  description (spoken only; the card shows no hint-bar text).
- Browsing results: with keyboard focus on a card, Shift+F10, the
  Applications key, or the screen reader's Show menu action opens a menu
  with Open on web. A right-click on a card opens nothing. Escape returns to
  the card. Cards for tones the plugin cannot load are disabled; their
  description starts "Unavailable in the plugin."
- Loaded tones: Tab to the tone tile and press Enter to open its card.
  Shift+F10 or the Applications key opens the tile menu; Up/Down selects an
  action, Enter activates, Escape closes. Space on the tile is reserved for
  reordering.
- In the tone card, Tab to Info and press Enter. The panel shows the
  description with MORE / LESS, Makes & Models and Tags. Focus moves to an
  invisible Description stop that reads the whole creator text (or to the
  sign-in/retry prompt), including after details finish loading; Tab reaches
  Makes & Models, Tags and View on TONE3000. Enter on View on TONE3000 opens
  the tone web page. Catalog details require sign-in; local file tones have
  no catalog Info button.
- Escape is the front screen's Back: it closes Settings, the tuner, the
  sign-in page, the tone browser or an open tone card, and returns focus to
  the control that opened it. In a text field, menu or dialog it acts on
  that alone.
- In an opened tone, Favorites announces Add to favorites or Remove from
  favorites and its checked state. Enter toggles it while retaining focus.
  Signed-out favorites are disabled.
- Enter on EQ moves focus into its controls. Bypassed EQ focuses EQ Power
  first. In the slider view, Tab visits adjustable gain faders; Up/Down
  changes gain by 0.5 dB, Shift+Up/Down by 0.1 dB, and Home/End select the
  minimum/maximum gain. NVDA exposes each fader's band, frequency and gain
  value. Cut bands have no adjustable gain in this view.
- Opening Tuner focuses its reading. Verify note, octave, hertz, and cents
  flat/sharp or in tune (within 5 cents). The first detected note is spoken
  once per opening while the reading has focus; Enter or R repeats. Tab
  reaches Show flats / Show sharps (the reading then spells accidentals that
  way), the mute toggle and Close tuner; Escape closes. Check no signal after the normal
  signal hold expires.
- Branch: in Stereo mode, activate Routing after an effect of either chain
  and pick Branch here from its menu (the menu's rows are pictures; verify
  each is announced by name, "Branch here" and "Merge here"). Verify the
  effects up to that point move to a group named "Shared chain before the
  branch", ahead of both chains, that Branch here is in no routing menu, and
  that focus is on "Remove branch" (between the shared chain and the
  chains). Activate it: the shared effects go back to the front of the chain
  the branch was made on, with that one press, and focus is on the Routing
  dot after the last of them.
- Merge: activate Routing after an effect of either chain and pick Merge
  here. Verify the effects after that point move to a group named "Shared
  chain after the merge", that both chains end on their last effect with no
  empty slot added, that focus is on "Remove merge", and that the pan rail
  keeps both pans live unless an amp follows the merge (then it shows MONO
  with both pans dimmed). With both a branch and a merge set, no gap offers
  Routing. Pick up an effect with Space: Right off the end of a chain
  carries it into the shared chain after the merge and Left off its start
  carries it back; Left off the start of a chain carries it into the shared
  chain before the branch; Up and Down from a shared chain go to the Left
  and Right chain; each move is announced with the chain's name and the
  position. Activate "Remove merge" (between the chains and the shared
  chain): the shared effects go back to the end of the chain the merge was
  made on, and focus is on a Routing dot. Tab walks the rig in signal order:
  the shared chain before the branch, Remove branch, the Left chain, the
  Right chain, Remove merge, the shared chain after the merge. In Mono mode
  a routed rig keeps its shared chains: verify moves and load messages name
  the chain while more than one is shown.

## Control groups and the period and comma keys

Related controls sit in named groups: Presets, Toolbar, the chain lanes
(Chain, or Left chain and Right chain in Stereo), Tone editor with its EQ
row, and Global controls with Input, Gate, Pitch, Tone stack, Spread or
Align, and Output. In the tone browser: Select Tone, Filters and Results.
In Settings: Settings pages (standalone), Display, NAM models, Audio
processing, MIDI Mapping, Presets, Diagnostics and Updates on the Plugin
page; Monitoring, Audio Interface and MIDI Inputs on the System page.
Groups do not change Tab order, except that the header and faceplate tab
left to right as they read.

1. VoiceOver: in the plugin, VO+Right walks the top-level groups.
   VO+Shift+Down enters a group; VO+Shift+Up leaves it. Check each group
   speaks its name.
2. Tab into the plugin, then press period and comma, with VoiceOver on and
   off. Focus moves to the first control of the next or previous group and
   wraps at the ends. With nothing focused the two keys do nothing here and
   reach the host, like any other key.
   On macOS the group's name is announced; NVDA and Narrator name the group
   as focus enters it. Shift+period (>) and Shift+comma (<) do nothing.
3. Check period and comma still type in text fields (preset name, tone
   search) and do nothing inside open menus, advanced decks or dialogs.
4. Open Settings from the account menu with the keyboard. Focus lands on
   Close settings; closing it (or pressing Escape) returns focus to the
   account button.

## What the automated speech checks cover

The Speech, Accessibility settings and Toggle clicks suites in
`SelfTests.cpp` walk every Tab stop on the main, tone editor, EQ, Info,
tuner, browser and both Settings screens and build the line a screen reader
would speak (name, role, value, state, description). They fail on a missing
name, a name over six words (tone titles excluded), a name that repeats its
role, text that reads as code, a value over 40 characters or with more than
two decimals, and status messages over 20 words. Run them alone and print
every line with:

```powershell
$env:T3K_UI_TEST_FILTER = "Speech"; $env:T3K_SPEECH_TRANSCRIPT = "1"
build/plugin/ui/testbed/UiTestbed_artefacts/Release/UiTestbed.exe --selftest
```

They do not hear NVDA, Narrator or VoiceOver; listen to a few screens after
changing names or hint copy.
