# Take a rig to another machine

**Export Presets** writes one ZIP you can carry on a USB drive. **Import Presets** adds copies to the destination library. You can try the restore without replacing an existing sound.

## Moving a preset with plug-ins

Save the preset after editing a plug-in. Export reads the last saved sound. It does not ask any running plug-in for new settings. A plug-in can include file references or private information in its own saved data, so share backups only with people you trust.

1. Open `backup.json` inside the ZIP. If present, `requiredVst3` lists VST3 names and `otherPlugins` lists AU, LV2 and LADSPA names with their formats. Both include bypassed slots and parked lanes. Install compatible versions and any samples on the destination computer.
2. Import the original ZIP. The transfer needs no installed plug-ins. It keeps a separate copy of the saved data for each occurrence, even if a name appears only once on the checklist.
3. In a desktop standalone build with plug-in hosting, open the preset. If a slot is offline, use **Reconnect** and pick the same format of the same installed effect. For example, an Audio Unit needs a compatible Mac. Its state cannot be applied to a VST3 with the same name. Check one distinctive setting before playing. In the combined build, Live preflight asks you to open rigs with third-party effects outside Live.
4. On a build missing a feature, you can import and export the saved library again without loading the sound. Avoid overwriting that preset in a build that treats an unfamiliar block as an empty slot.

The checklist is only a reminder. It never authorizes or installs a plug-in. It can omit unusable names. When space is tight, the ZIP keeps the original preset data and can omit the checklist and plug-in warnings from the index. If a recorder build marks a take’s preset with `pluginStateIncomplete` because a plug-in could not save its settings, exporting that imported preset shows a warning. A normal preset save that fails produces no new preset to back up.

## Before the show

1. Save each rig as a named preset. If your build has Scenes, store the scenes first, then save or update the preset. An unsaved edit in the current window stays on that machine.
2. In **Plugin Settings**, choose **Export Presets**. Save the ZIP under a new name. Check the message after saving. Keep the previous backup until you have tried the new one.
3. On the other machine, choose **Plugin Settings** → **Import Presets** and pick the ZIP. A standalone `.t3kpreset` works too if you need only one sound.
4. Disconnect the network and load the imported presets. In a build with Live, reopen Live and select the imported setlist. Check its first sound, repeated positions and last sound. In a build with Scenes, recall each saved scene.

Timed changes travel with each position in a setlist. If the verse plays twice,
the two occurrences keep their own times. Untimed positions stay manual.
In a build with timed Live cues, select the imported list and enable the clock
when you are ready. Import never starts playback. Older readers can ignore
the optional times and may lose them if you edit or re-export the list there.

For example, importing a set that plays Verse, Chorus, Verse into a library that already has Verse creates Verse (2). Both verse positions point at that same new copy. The old Verse stays untouched. A second Festival setlist becomes Festival (2).

## What travels

| Included | Stays on this device |
| --- | --- |
| Saved user presets in library order, with embedded NAM and IR data | Unsaved changes, undo history, audio recordings and DAW sessions |
| Built-in effect order, settings, block EQ, routing and bypass state | Running delay and reverb tails, A/B scratch copies and MIDI assignments |
| Plug-in format, slot identity and the state each plug-in saved | Plug-in software, licenses, local approval records and external sample libraries |
| Saved scenes inside a preset, if present | Audio device, calibration profiles and MIDI mappings |
| Custom setlists, repeated positions, optional cue times, program-by-position mode and the factory presets they use | The selected setlist, account session and other app preferences |

Factory sounds used in a set become user copies on import. Unused factory sounds stay out of the archive. For a folder with multiple models, only the variants embedded when you saved the preset travel with it. Keep the original folder if you need every variant.

A new copy can have a different library program number. Check controllers that address library numbers directly. Scenes and Live each require a build with that feature to play or edit them. A build without Scenes can copy the saved bank during transfer but may drop it when you edit and re-save the preset.

## If something is missing

- **Missing model.** The ZIP preserves the saved settings and whatever model data the preset contains. To play it offline, load the named preset on the source machine, wait for the model to load, save it and export again.
- **Missing preset.** A deleted song keeps its position and last known name in Live. Replace that position before the show. It will never select a different preset with the same name.
- **Presets only.** If the setlist settings cannot be read, you still get your presets. Reopen Live and check the lists before exporting again. For an incomplete library, check the `warnings` array in `backup.json` inside the ZIP for the affected presets and positions.
- **Failed checksum.** Copy the original ZIP again or use the previous backup. Checksums detect damaged preset bytes. They do not authenticate the author or prove the audio engine can load every model.
- **Library busy or setlists changed.** Finish any edit in the other window and import again. A library holds up to 64 custom setlists with up to 128 positions each.

## File format and rollback

Preset-only ZIPs keep version 1. New exports include a SHA-256 digest per preset in manifest order. Legacy version 1 files without digests are still readable. A ZIP with custom lists uses version 2 so an old importer rejects it instead of silently discarding the lists. Each available slot contains a zero-based index into that ZIP's `presets` array. A missing slot carries a `missing` string with its last known name. The importer assigns new preset IDs, rebuilds the slots and refreshes their display names.

The exporter locks the library while copying the selected presets, then releases it before compressing and reading back the temporary ZIP. The final copy still depends on the destination drive or storage provider.

Use the local preset folder for editing. A filesystem that does not support locking can report a busy library. Closing an editor leaves the transfer with its processor. Removing the plugin cancels preparation and waits for any pending file operation or commit to finish. A slow storage provider can delay this step.

The importer stages the full selection before installing files. It checks the library again under a write lock, writes the new order, then replaces only the setlist preference if it still matches the value read before staging. Lists with only missing or empty positions can travel on their own without changing preset order. A refused write rolls back the added files and the order. The library and settings live in separate files. A process crash or storage failure during the last writes can require manual recovery.

A ZIP can contain up to 4,096 presets, 256 MiB per preset and 2 GiB total, including an index of up to 1 MiB. Keep space for temporary copies on both machines.
