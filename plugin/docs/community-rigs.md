# Sharing rigs

## Send the current rig

Open the preset menu and choose **Share Rig**. Give the recipe a public
name. You can also enter a TONE3000 username and a style, artist or genre.
Leave these fields blank to omit them. Anyone who receives the file can
read these fields. The plugin never fills them from your account.

**Export File** writes one `.t3krig` file for you to send. **Keep in Library**
saves a copy on this device. Both use the current committed chain, including
unsaved settings. An audition in progress stays out of the recipe.

The recipe references catalog models and carries the signal path, stereo
routing, block settings, EQ and the same faceplate controls as a preset.
Replace local or private tones with public TONE3000 tones before sharing.
The file excludes model and IR bytes, artwork, source filenames, block IDs,
account and session data, URLs and machine settings.

## Try a shared file

1. Open **Community Rigs** in the preset menu and choose **Open File**.
   Preview the model IDs, signal order, bypass and mix settings. A tone
   link opens the original tone on TONE3000. The optional profile link
   comes from a self-reported handle. It does not verify authorship.
2. Choose **Keep in Library** to retain the recipe for offline browsing.
   Search by name, creator, style, format or ID. The **All** button cycles
   between all rigs, mono and stereo. **Remove** asks for confirmation
   before deleting the library copy. Your original file stays in place.
3. Sign in to TONE3000 and choose **Download Models**. The plugin requests
   the exact tone and model IDs from the catalog and prepares the engines
   while your rig keeps playing. Review the resolved tone names and creator
   credits. A missing, private or incompatible model stops the load.
   Cancel interrupts the current model request. The downloader runs on
   its own worker, so a stalled request leaves normal preset loads available.
   Recipes with only faceplate controls can be prepared offline.
4. Save any changes you want to keep before choosing **Load Rig**. It
   replaces the live chain and faceplate controls. The normal preset undo
   restores chain settings only. If the host or input settings change and
   the prepared engines no longer fit, the current rig stays in place.
   Prepare the recipe again to retry. No saved preset is overwritten. Use
   **Save Preset** under a new name to retain a playable offline copy with
   model data. A recipe by itself needs the catalog for each new load.

Community Rigs stores recipes in a separate folder next to Presets, with
identical content stored once. The existing preset backup in Settings
covers saved user presets. Recipes are separate. Public uploads, online
discovery, ratings and reviews would require a hosted service. This version
shares files directly and makes no requests to a URL supplied by a recipe.

## Compatibility and checks

Version 1 uses bounded, pipe-delimited UTF-8 records. A recipe can contain
up to 16 models in 32 KiB. Model downloads have a combined 128 MiB limit.
The reader checks the version, record layout, IDs, numeric bounds, switch
values and EQ band roles. It builds fresh block identities from these
fields. A changed control list or parameter mapping needs a versioned
migration.

Use the `SharedRigTest.*` DSP filter and the `Community Rigs` UI self-test
filter. The DSP tests compare stereo output with local test IRs. A fixture
download supplies real NAM data to verify Spread Pre, stereo transitions
and refusal after a settings change. A simulated blocking read exercises
cancellation. The UI tests use a mock session and backend.
Capture `chrome-preset-browse`, `chrome-share-rig` and
`chrome-community-rigs` in UiTestbed to inspect the menu, export fields and
resolved preview. For a live check, export a public NAM and IR chain from
one instance, open it in a second signed-in instance, cancel a download,
then finish one and confirm the load. Save under a new name and verify
that preset with the network disconnected.
