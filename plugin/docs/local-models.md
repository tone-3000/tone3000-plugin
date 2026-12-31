# Local models: drop / picker loading

A local `.nam` file, an IR `.wav`, or a folder of them loads as a local
block, no browser or account involved: dropped on a tile, or picked via the
tile context menus' **Load File / Load Folder** (a native OS file dialog).
The design goal is that local files are a second-class *entry point*, not a
second-class block: once in, they ride the exact catalog pipeline
(background load, in-memory model cache, undo, duplication, presets, DAW
state), and the code branches on "local" in only a handful of places.

Entry points: both the drop and the picker land in
`plugin/ui/services/LocalFiles` (`drop` / `pick`), which hands a path to
`TONE3000Processor::loadLocalTonePath` in
`plugin/src/ProcessorModelLoader.cpp` (on iOS, security-scoped URLs to
`loadLocalToneUrls`; see `docs/ios.md`). Behavior is pinned by
`test/src/local_load_tests.cpp`, which drives the byte-array sibling
`loadLocalTone` ({ name, base64 data } entries: the shape the UI used before
it had file paths, kept because the tests feed files that way).

## Drop and picker

Dropping a file or folder onto a tile (`juce::FileDragAndDropTarget` on the
gallery tiles) and right-clicking a tile for **Load File** / **Load Folder**
(a native `juce::FileChooser`) are the same route with two front doors: an
insert slot adds, a tone tile swaps in place.

`loadLocalTonePath` reads the bytes straight from disk. A folder is walked
recursively; the majority extension decides NAM vs IR, the folder name
becomes the tone title, and each file becomes one model named after it
(300 files / 50 MB each max, matching the catalog's per-tone model limit,
in natural name order). A single file must be `.nam` or `.wav` and is titled
from its name.

Each file is validated at load time (`.nam` must parse and pass the A2
shape check, `.wav` must open as real audio) so a bad file is a toast, never
a retry badge. Survivors are stashed (below) and wrapped in a synthetic tone
JSON: `id: 0`, `local: true`, and each model's `model_url` pointing at its
stash copy with a `file://` URL (plus its `content_hash`, see
[TONE3000 identity](#tone3000-identity)). From there `loadTone` takes over, and
`fetchModelFromUrl` resolves `file://` URLs from disk instead of the
network.

While a file is open for validation, its gear is inferred best-effort so a
lane of local tiles isn't a row of identical file glyphs: a `.nam`'s
`metadata.gear_type` (free text written by the trainer; only the common
spellings map, e.g. `amp` / `pedal_amp` / `preamp` → `amp`, `amp_cab` →
`amp-cab`, `studio` → `outboard`) and, for an IR, cab length (at or under
the short/long cutoff → `cab`). The result is the same catalog `gear` id a
TONE3000 tone carries, set on the tone from its first file; when nothing
matches, `gear` is simply absent and the tile keeps the generic file glyph
(`ToneImage`).

The picker isn't sugar: it covers users who never think to drag-drop, works
signed out, and is the only route on iOS (the Files app has no drag into the
plugin). Drops work on every desktop platform, Linux included.

## TONE3000 identity

A local file that is a copy of a TONE3000 model is shown as the tone it
belongs to: its artwork, title, gear, creator and counts, with the info
panel, share link and favorite toggle of any catalog block. The block
itself stays what the file made it. Its audio, its stored state and its
model picker (the user's own files) are untouched; the identity is a way of
showing the block, worked out from what the file plays.

**The hash.** While a file is open for validation, native also computes its
content hash (`plugin/include/ContentHash.h`) and stores it on the model as
`content_hash`:

- `.nam`: `nam-content-v1`, a SHA-256 over the weights alone, each rounded
  to a float32. Renaming the file or editing its metadata keeps the hash.
  The recipe is NAM's own (the `weights_hash` a trainer writes into
  `metadata`); the plugin always computes it from the weights, so a file
  with no stamp, or a wrong one, hashes the same as any other.
- `.wav`: `ir-content-v1`, a SHA-256 over the WAV's `data` chunk as stored.
  Retagging keeps the hash; re-encoding or resampling changes it.

TONE3000 stores the same hash for every catalog model. A file that cannot
be hashed (malformed weights, no `data` chunk) simply has no `content_hash`
and no identity. `test/src/content_hash_tests.cpp` runs NAM's reference
vectors (`test/files/nam-content-v1-vectors.json`) and independently
computed IR values.

**The lookup.** `ToneIdentity` (`plugin/ui/services`) watches the chain.
For each local block it takes the hash of the file the block is *playing*
and, when the user is signed in, asks TONE3000 for it
(`GET /models/lookup?content_hash=`, then the tone of the oldest matching
model the user can read). Only the hash leaves the machine, never the file.
The identity follows the active model, so switching files in the picker
can change the tone shown.

**The pack.** A tone that is found brings its other models with it:
`ToneIdentity` lists the tone's models once (each carries its
`content_hash`) and every file with one of those hashes is known as that
tone without being asked about. Moving between the files of one tone pack
therefore changes nothing on screen and sends nothing. A file from
elsewhere is asked about on its own: it is shown as the different tone it
matches, or as the plain local file it is. If the list cannot be fetched,
the pack's files are simply asked about one by one.

**Derived, never stored.** Nothing is written back to the block: answers
live in the UI for the editor's lifetime and are dropped at sign-out (a
match can be one of the account's private tones). A preset or project
carries the hash with its local models, so wherever it is opened the same
tone is found again. Signed out, offline, or with no match, the block is
the plain local file described above; a failed lookup is retried the next
time the chain or the session changes, once it is 30 s old.

**In the views.** `ToneIdentity::shown(block)` returns the block as it is
displayed, and the tile and the detail card show that. Two independent
facts describe a tone there: `local` (the models are the user's files: the
picker lists them and nothing downloads) and `inCatalog()` (the tone has a
TONE3000 page: counts, info, share and favorite apply). A matched local
file is both.

## One stored model list, one exception

Catalog tones store only the *active* model natively; the picker pages the
full catalog from the API. Local tones have no API, so their model list is
the dropped files and stays whole in the stored tone JSON:
`parseToneForLoading` and `switchModel` skip their pruning for local tones,
and the tone summary ships each local model's `model_url` so the picker can
drive switches (which also work signed out; nothing downloads).

## Folder artwork

A folder loaded with **Load Folder** (or dropped) can carry its own tile
image: a file named `folder` or `cover` with a `.png`, `.jpg` or `.jpeg`
extension, directly inside it. Names match whatever their case; when there
are several, `folder` outranks `cover` and the extensions rank in that
order. A missing, oversized (16 MB) or unreadable image is skipped and the
load goes on without it. Loading single files never looks for one.

At load time the image is centre-cropped to a square, scaled down to at
most 512 px (the side the UI caches artwork at) and written to the stash as
a JPEG. The tone names that copy in `local_image`, a stash URL like a
`model_url`. It is not in `images`, which only ever holds catalog artwork.
Presets and DAW state embed the JPEG bytes beside the model bytes
(`LocalImage`), and a restore writes a missing stash copy back, so the
image follows the preset to any machine. `isLocalArtwork` gates what the
stash takes from a preset: a JPEG no larger, in bytes or pixels, than a
load writes, checked from its header before anything is decoded.

The UI loads the stash copy through `ImageLoader` like any other artwork.
A block shown as a TONE3000 tone (above) draws that tone's artwork; the
folder's image is drawn when the block has none (`ToneSummary::artwork`),
and the gear or file glyph when there is neither.

## The stash

`<app-data>/TONE3000/LocalModels/<file-hash>-<size>.<ext>` is the local
equivalent of "the server": the copy that cache-lost reloads (undo after a
remove, retry) re-fetch from, stable even after the user's original file
moves. Folder artwork lives here under the same naming and
lifecycle. Names are addressed by the file's bytes (an FNV-1a hash, unrelated
to the `content_hash` above: two files with the same weights and different
metadata are different files here), which dedupes re-drops.

Its lifecycle is self-maintaining:

- **Liveness is mtime.** Every use re-stamps the file: stash writes, reads
  in `fetchModelFromUrl`, and cache-hit loads via `refreshLocalStashCopy`.
  Restoring a preset or project re-stamps every file its local tones name,
  not only the active model's (`touchLocalStash`).
- **GC.** `cleanLocalModelStash` (once per process, off-thread) keeps the most
  recently used 1 GB and deletes what is older, never a file used within the
  last week. Age alone must not delete: a saved preset or project can be the
  only thing naming a file, and the GC cannot see DAW projects
  ([issue #490](https://github.com/tone-3000/tone3000-plugin/issues/490)).
  Clearing on startup would be wrong too: instances in other processes may
  still hold undo history that references the files by path.
- **The name is the address.** A block's `model_url` persists the stash
  path absolutely, in presets, DAW/app state and undo snapshots. Reads go
  back through `resolveLocalModelFile`, which falls back to the same file
  name under the *current* stash root when the stored path is gone. A path
  this machine wrote always still exists, so desktop loads are untouched; the
  one desktop case it changes is a preset or state carrying a stash URL from
  another machine, which re-stashes locally from the embedded bytes
  instead of reading the embedded cache alone. It is what keeps iOS working:
  the app data container's UUID rotates on every reinstall or app update.
- **Self-healing.** Presets and DAW state embed the bytes of the models that
  were loaded (`ModelCache`), so those reopen without the stash, on any
  machine. A folder's other models are only in the stash. When
  such a load hits the embedded cache and the stash copy is missing (GC'd,
  or a different machine), `refreshLocalStashCopy` writes it back, so undo
  and retry keep working there too.
- **A writable root, even after damage.** The app-data folder can exist
  without being writable: a sudo'd run of an older `install-plugin.sh`
  (it wrote the user Factory folder, and macOS sudo keeps `$HOME`) or a
  restored backup leaves it root-owned, and every stash write then failed as
  "Couldn't store the dropped file" while reads kept working
  ([issue #76](https://github.com/tone-3000/tone3000-plugin/issues/76)).
  `ensureWritableDir` (constructor, once per process, plus the stash and
  preset write paths) puts the write bits back in place when the user still
  owns the folder; otherwise it renames the folder aside to an `.unwritable`
  sibling (the parent belongs to the user even when the folder doesn't) and
  recreates it fresh. Nothing is deleted, and the log names what it did.
