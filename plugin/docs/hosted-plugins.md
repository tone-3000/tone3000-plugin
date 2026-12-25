# Use an installed effect in the signal chain

Turn on **Show Plug-ins** in the standalone app to add effects from your
computer. It starts off. You can play a saved rig without browsing the
online catalog.

| Desktop app | Installed effects | Controls inside the card |
| --- | --- | --- |
| Windows | VST3 and LV2 | The plug-in editor or its parameters |
| macOS | VST3, LV2 and Audio Unit v2 components | The plug-in parameters |
| Linux | VST3, LV2 and optionally LADSPA | The plug-in parameters |

Select the window button to open the editor separately. VST3 and Audio
Unit effects can show their own interfaces. LV2 uses the host parameter
controls in both places so a change made during bypass can be saved before
the next audio block. Vendor-only LV2 controls are unavailable. The Linux build
detects the LADSPA SDK header at configure time. Install the development
package before configuring if you need this format. LADSPA effects must
support in-place processing and have matching mono or stereo input and
output widths. The host gives them the 48 kHz processing rate at creation. Supported inserts are
independent of the formats in which a DAW can load TONE3000. You cannot
insert CLAP, VST2, AUv3 or AAX binaries.

## Add and edit an effect

1. Open **Plugin Settings → Display** and enable **Show Plug-ins**.
2. Select the **+** where you want the effect. Choose **Plug-ins** in
   Select tone. The list shows names and formats from standard folders.
   For a different location use **Browse for plug-in...**. Choose the
   whole .vst3, .lv2 or .component bundle, or a supported single file.
3. Pick an effect you trust. Its controls appear between the input meter
   and the mix and output controls. The card also has power, EQ and
   dry/wet mix. Turning off **Show Plug-ins** hides the picker and keeps
   existing tiles editable.
4. Select the window button in the card header to move the editor to its
   own window, for example to make it larger. The card then shows
   **Show in card**. Select it, select the header button again or close the
   window to bring the editor back. A window stays open when you leave the
   card.

On Windows the editor is a native window, so TONE3000 cannot transform it
like its own controls. An editor that supports VST3 content scaling follows
window zoom and fits between the knobs. Large editors can shrink to one
third of their normal size. If the editor needs more room or ignores
scaling, scroll inside the card or use the window button. The In, Mix and
Out controls stay in place. Popovers, toasts and dialogs that open over the card cut out the
part of the editor beneath them. Use the separate window when an editor is
hard to use at the card's size.

To hear order matter, put a compressor before an amp, play a short riff,
then drag it after the amp. The first placement changes how hard the riff
drives the amp. The second controls the volume of the distorted result.
Duplicate a tile for two independent settings. Undo and Redo change the
chain. They leave the editor of a retained effect open and preserve edits
you made there, inline or in a window. Use the vendor's own history for
changes inside its editor.

## Save a rig or move it to another computer

Save the preset after editing. The preset stores the effect's identity and
the state it supplies, up to 16 MiB per slot. Third-party plug-ins may
include private paths or other identifying information in their state.
Review what you share. The preset does not install a plug-in, transfer a
license or include samples and other external dependencies.

Selecting a file records a local approval for that effect on this computer.
Only this local record can supply a path for automatic recall. On a new
computer, a missing or unapproved slot says **Offline** and passes audio
through. Open the tile, select **Reconnect** and pick the original effect in the same format.
Another effect cannot claim its settings. Keep the original preset until
you have checked the sound.

Mobile, DAW builds and desktops without the required format keep the slot offline.
A Mac Audio Unit cannot substitute for a VST3 with the same name.
Older versions see an empty insert. Saving with an older version loses the
slot, so keep a separate copy.

## What to expect

- These effects run in the app process. A faulty binary can hang or crash
  the app. Listing filenames does not execute them. Choosing a file does.
  If the app exits while automatically loading an effect, the next launch
  leaves that effect offline. After checking the installation, use
  **Reconnect** to select the effect again. This recovery applies only
  to loading. It cannot catch a crash during playback.
- The host negotiates matching mono or stereo main buses. Extra buses are
  disabled. Instruments, sidechains, MIDI routing into an effect, transport
  sync and parameter automation are outside this feature. A bundle with
  multiple effects initially opens its first eligible class.
- Each instance runs at the chain's 48 kHz base rate. The app converts the
  device rate and keeps oversampling outside the plug-in. A mono lane feeds
  both stereo inputs and averages their outputs. A mono effect averages a
  stereo input and returns the result to both channels. In Dual Mono,
  the host bypasses mono-only effects to keep the inputs separate.
  Before a single-voice
  amp or a mono output, the host averages the two channels so even a hard-right
  return reaches the amp. After the last amp a stereo return stays stereo
  with Spread off. Post Spread builds its double from the left channel.
  Choose Pre or leave Spread off to keep a stereo effect's own image.
- The Mix control compensates the effect's reported latency within its
  preallocated delay capacity (at least 4096 samples, at most 48000).
  Bypass returns to the undelayed input. This does not align parallel lanes.
  Choose low-latency plug-in settings for live playing. Bypassing and
  reloading can clear effect tails.

## Check a build

Run the `HostedPluginTest.*` processor tests to check that an unavailable
effect passes audio, survives copy and state restore, and ignores paths in
the saved state. To exercise a vendor editor, run the desktop standalone
and follow the steps above. Change a control inline, move the editor to a
window and back, then toggle the block's power and undo it with the editor
open. Check that the same control value remains. Change the window zoom and
open a toast over the card. Check that the editor scales or scrolls
and never draws over the header, the toast or a dialog. Save and reload a
preset and verify that value again. Remove a duplicate while its editor is
open and undo the removal. Reconnect an offline slot with its card open and
check that the editor appears in the card. In a clean profile, verify that
the slot stays offline until you reconnect the same effect.

To check LV2 parameter recall, use a test effect with a writable integer
patch property spanning 0 through 22. Set it to 13 with playback stopped.
Save the preset, reload it and check both the displayed step and the first
processed block. A gain of 13 must turn 0.005 into 0.065. Repeat with a
continuous gain of 1.5 to check that fractional settings are unchanged.

The `HostedEditorLayoutTest.*` processor tests cover the clip region and
the scale choice. The UI testbed's **Plug-in card** self-test covers the
card's inline, window and offline states with a stand-in for the native
view.
