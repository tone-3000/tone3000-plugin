# The UI (JUCE/C++): design

The plugin UI is native JUCE components (`plugin/ui`, `namespace t3k::ui`):
every screen is drawn and laid out in C++, with no browser engine. This
document is the design reference: the rules the code follows (§2), how it is
put together (§3), the technical decisions behind it (§5), where each
component's layout numbers come from (§6), how it is tested (§7) and the
networking cases it has to survive (§8). The working guide (build, testbed,
conventions) is [`plugin/ui/README.md`](../ui/README.md).

The layout was ported from a React implementation of the same design. That
source is not in the tree; components that took their numbers from it name
the file in their header comment, and §6 maps those names to the C++.

---

## 1. Scope

- One native `AudioProcessorEditor` (`NativeEditor`) renders every screen
  and owns every interaction, including the networking edge cases (offline,
  retry, token refresh, cancelled flows).
- The UI is a client of the processor. It does not change DSP, the
  processor API, presets, the state schema or MIDI mapping.
- Sign-in runs in the system browser (an in-app sheet on iOS) and completes
  through a loopback redirect. Tone discovery is native: the Select tone
  screen searches the TONE3000 API directly.
- macOS, Windows, Linux and iOS run the same code, with platform branches
  only for touch / iOS and for the standalone app.
- A standalone testbed app (`plugin/ui/testbed`) drives the UI from fixture
  data: the UI's capture, pixel-diff, unit-test and benchmark tool.
- Where JUCE cannot do what the design's CSS does (backdrop blur, text
  shadows), the closest faithful equivalent is used and noted in §5.

## 2. Ground rules

- **Layout numbers have a source.** A component ported from the React
  design names that file in its header comment (`port of KnobControl.tsx`);
  its constants come from the design's theme and that component's styles,
  not from eyeballing screenshots. The name is lineage: the reason a number
  is what it is. A component with no React ancestor needs no such note.
- **1 design px = 1 JUCE logical unit.** The root component is laid out in
  the fixed `1024 × 578(+chrome)` design space and scaled with one
  `AffineTransform`; children never see the scale.
- **The UI never touches audio state directly.** All reads and writes go
  through `ui::Backend`, implemented by `ProcessorBackend` in the plugin and
  `MockBackend` in the testbed.
- **Message thread only.** Network and image decoding run on a `ThreadPool`;
  results hop back with `MessageManager::callAsync`, guarded by
  `AsyncScope`, `Component::SafePointer` or a generation counter.
- **Repaint what changed.** Meters repaint only their own bounds at ≤30 Hz;
  chain re-layout happens only when the `revision` changes. Layers that
  only change on interaction but sit over a live one (the EQ curve and
  sliders over the spectrum) are `setBufferedToImage` so a tick blits them.
- **Rendering.** Plain JUCE 2D: Direct2D on Windows (GDI only under Wine),
  CoreGraphics on macOS. On macOS the editor is built with
  `JUCE_COREGRAPHICS_RENDER_WITH_MULTIPLE_PAINT_CALLS` so each dirty rect
  paints on its own through a Metal-backed layer; plain CoreGraphics merges
  them, and the two meters would repaint the whole plate between them 30
  times a second. Rasterisation stays on the CPU either way. No
  `juce_opengl` context: it fights host compositing and would drop Windows
  to the software renderer.
- **No new dependencies** unless a JUCE module already ships it.
  `juce_animation` covers tweens; `juce_cryptography` covers PKCE SHA-256.

## 3. Architecture

```
TONE3000Processor ──► ProcessorBackend : ui::Backend ◄── MockBackend (testbed)
                                  │
                       ┌──────────┴──────────┐
                       │      ui::Services   │   owned by the editor; one per editor
                       │  UiClock            │   the one 30 Hz tick every poller shares
                       │  ChainStore         │   revision poll + optimistic edits
                       │  MeterStore         │   level/CPU feed, per-meter subs
                       │  PresetStore        │
                       │  AudioDeviceStore   │   standalone only
                       │  MidiMapStore       │
                       │  ToneSession        │   tokens, user, refresh, sign-in phases
                       │  Tone3000Client     │   REST calls (HttpClient)
                       │  ImageLoader        │   async artwork/avatars, one small square per URL, 48 MB budget
                       │  ConnectionGate     │   online/offline probing
                       │  UpdateCheck        │
                       │  HintBus            │   help text + pin
                       │  Toast, Banners     │
                       │  Pointer            │   touch or mouse, from the input that arrives
                       │  UiPrefs            │   PropertiesFile; see README "Settings and where they live"
                       └──────────┬──────────┘
                                  │
                 PluginRoot (1024 × H design space, AffineTransform scaled)
                 ├─ PluginHeader ─ PresetBar / AccountMenu / StereoModeToggle
                 ├─ AppBanner (window grows first, then the strip appears)
                 ├─ middle: ChainView | BlockDetail | TunerView
                 ├─ Faceplate (knobs, Gate / Pitch / Spread / Align / Match groups)
                 │  (ToneBrowser takes over middle + Faceplate while open;
                 │   SignInScreen takes the same slot while a sign-in runs)
                 ├─ HintBar
                 └─ overlay layer: Settings, ConnectionModal, UpdateNotice,
                    popovers (ContextMenu, ImageDeckPanel, ...), ToastView
```

Ownership: `NativeEditor` owns `Services` then `PluginRoot`; components hold
references to the services they need and register as listeners in their
constructor, unregister in their destructor. No singletons.

Data flow: stores are the only things that call the backend. Views subscribe
to stores (`juce::ListenerList`), read plain structs, and call store actions.

### Threading

| Work | Thread | Hand-off |
| --- | --- | --- |
| Backend calls (`processor.*`) | message | direct (the processor API is message-thread safe) |
| HTTP (T3K API, update check, connectivity probe) | `ThreadPool` (2 threads) | `callAsync` + request generation guard |
| Image download + decode + resample to a 512 px (art) / 64 px (avatar) square | `ThreadPool` (4 threads, `ImageLoader`'s own) | `callAsync` + `WeakReference`; the component's own final resample to its box is a sub-ms pass from that square |
| OAuth loopback listener | dedicated `juce::Thread` | `callAsync` |
| Meters, spectrum, tuner, chain revision | message, `UiClock` 30 Hz | direct |

## 4. Source layout

The annotated tree is in [`plugin/ui/README.md`](../ui/README.md#layout).
The shape: `core/` has no JUCE components (theme, fonts, icons, text, math);
`model/` turns `juce::var` into structs; `backend/` is `ui::Backend` and its
processor implementation; `services/` holds the stores and the TONE3000
stack; `widgets/` are reusable controls that know nothing about services;
`views/` are the screens, wiring widgets to services; `testbed/` is the
`UiTestbed` app. Two files per component (`.h` + `.cpp`), CamelCase.

## 5. Technical decisions

### 5.1 Scaling and stretch
`core/WindowFit.h` decides how a window box holds the design, for the editor
and the testbed host alike. The width picks the scale (`s = w/1024`), and
`root.setTransform(AffineTransform::scale(s))` applies it, top-anchored and
horizontally centred. Mouse coordinates are transformed by JUCE. Text
rendered through a scale transform uses the platform rasteriser at the final
size, so glyphs stay crisp.

The height is free above the aspect-locked minimum `minDesignH = 578 +
bannerHeight + hintBarDelta`. Whatever the box has over `minDesignH * s`
becomes the root's *stretch* (`PluginRoot::setStretch`, design px, capped at
`design::kMaxStretch`): the content column between header and faceplate
grows by it while header, faceplate and chrome strips keep their heights.
Screens in the column keep their title row under the header and centre the
content below it in the room (`ChainView`'s lanes, `BlockDetail`'s card) or
fill it (the tone browser, Settings, the tuner, sign-in). At stretch 0
nothing differs from the fixed design. A box too short for its width (a host
that refused a resize) scales by height instead and letterboxes
horizontally, so the UI is never squished or clipped.

`design::FitConstrainer` is the matching resize policy for desktop windows:
width between 1x and `kMaxScale`, height from the minimum for that width up
to `kMaxStretch` more design px. It overrides `checkBounds` (the standalone
window and corner drags go through it) and keeps its static limits pointed
at the current width for hosts that only read min/max (VST3, CLAP). iOS has
no resize at all: the kiosk window hands the editor the screen, and a 4:3
iPad in landscape stretches the column by roughly 90 design px instead of
letterboxing.

The scale and the stretch persist on the processor as `editorScale` and
`editorStretch` (with `editorExtraHeight` for the chrome), so a window
reopens at the shape it was left in.

The shell also publishes `s` as `Services::zoom`. The tone browser's body
(everything under the ← SELECT TONE row) subscribes and counter-scales by it
(`setTransform(scale(1/s))` over the same design-space area, bounds in
screen pixels), so the search box, filter row and cards hold their 1x size
and a larger window shows more: the controls widen with the column, the
cards fill two columns, three once three fit at the default 392px card
width. `Popover` adopts its anchor's scale relative to the overlay layer, so
the filter menus opened from that body are 1x as well.

### 5.2 Fonts
Roboto Mono (Regular, Bold) and Arimo (Regular, Bold, Italic, Bold Italic)
are embedded (both Apache-2.0, `plugin/ui/assets/`). The design's
`Arial, sans-serif` maps to the installed Arial on macOS, Windows and iOS.
JUCE on Linux matches family names against the font files it scans, not
fontconfig's aliases, so a machine without Arial would get a null typeface
(height 0, NaN ascent: text at NaN positions, and the software renderer
writing out of bounds; on x86 the NaN→`INT_MIN` conversion freezes the
standalone's Settings screen). `Fonts::sans` therefore checks once per
process whether Arial resolves and otherwise uses the embedded Arimo, whose
metrics are Arial's, so line boxes and wrapping are identical. Weight
600/700 → Bold. `Fonts::mono(px)` / `Fonts::sans(px, bold)` are the only
constructors used; the embedded typefaces are built once and shared.

### 5.3 Icons
`script/gen-lucide-icons.mjs` reads the `__iconNode` arrays from a pinned
`lucide-react` (installed into a temp dir for the run) for the icons in its
`ICONS` list and emits SVG strings into `LucideIcons.h`. `Icons::draw(g, id,
bounds, colour, strokeWidth)` parses once into a `Drawable`, caches per id,
tints via `replaceColour`. Stroke stays 2 viewBox units, so it scales with
the box, like lucide.

### 5.4 Text
- Single-line ellipsis: `GlyphArrangement::addFittedText` with 1 line.
- Multi-line clamp (2-3 lines): `TextLayout` from `AttributedString` with
  the height cap, then trailing ellipsis on the last line (helper in
  `Paint`).
- Mixed weights in one run (banners): `AttributedString`.
- Letter-spacing (`0.02em` uppercase labels): `Font::withExtraKerningFactor`.
- Baselines land where Blink puts them: `Fonts::cssBaseline` rounds ascent
  and descent to whole pixels and floors the half-leading;
  `Fonts::normalLineHeight` is `line-height: normal` for Arial (14px → 16,
  not 17). `paint::cssLine` draws one nowrap/ellipsised line that way;
  `RichFlow` (core/RichText) is the wrapped, mixed-style paragraph, with
  `InlineBox` runs for chips and icons that ride the text line.
- Fractional layout (settings forms): the design stacks `1.45`-line-height
  paragraphs, so box tops fall on fractions and Blink snaps each box and
  each baseline from its *absolute* position. `FormItem` keeps float
  heights, `placeChild` snaps edges like `PixelSnappedIntRect` and hands the
  lost fraction down (`subpixelTop`), and text painters add it back before
  rounding. A bare `<span>` in a plain `<div>` also shares its line with the
  16px body strut (`FormLabel::setStrut`), which is why some section labels
  are 18px tall and others 17.

### 5.5 Blur / shadows
CSS `backdrop-filter: blur(4px)` on the full-window scrims: `ModalLayer`
asks the root for a half-resolution snapshot of everything beneath the
overlay layer (`PluginRoot::snapshotBeneathOverlay`), runs `core/Blur`'s
three-pass box blur over it (a few ms) and redraws it a few times a second
so the meters keep moving softly behind a dialog. The
in-place `BusyOverlay` (a reloading list) keeps the 50 % scrim alone.
`box-shadow` → `DropShadow`; `text-shadow` → draw twice with offset.

### 5.6 Animation
Only transitions that carry state animate: dims (`DimGroup`, the EQ views,
a disabled tile's image), the pill toggle, the tuner's in-tune mark. All
run through `core/Tween` (`AlphaTween` for opacity), which is
`juce_animation`'s `ValueAnimatorBuilder` + `VBlankAnimatorUpdater`: one
frame per display refresh, CSS `ease`, snapped when the owner isn't showing.
Decoration snaps: the banner strip, the toast, the tile chrome and the
gallery's routing dots appear and disappear in one frame.

### 5.7 Overlays and dismissal
`PluginRoot::overlays()` returns the top layer. `Popover` positions itself
relative to an anchor rectangle, clamped to the window edges, and dismisses
on outside pointer-down or Escape through a root `MouseListener`. The
overlay layer is not a child of the element that opened the menu, so a
`Popover` watches its anchor (or the component a context menu's point was
given in) with a `ComponentMovementWatcher` and re-places itself on every
move of it or an ancestor: a wheel or drag on the chain lane, the settings
page or the filter row carries the open panel along, and once the anchor
has left its viewport altogether the panel dismisses (`PopoverFollowTests`).
`ModalLayer` is the modal base (blurred scrim + centred content, every
press swallowed); `ScrimMessage` is the card-less column (glyph or dots,
copy, pill row) the connection modal uses. `PluginRoot` owns one instance of
each modal and rebuilds it from its store on the next message-loop turn (a
store change usually arrives from inside the modal's own button handler),
stacked update notice, then connection modal. A sign-in in flight is not a
modal but a page: `SignInScreen` takes the tone browser's slot (see the UI
README, "Sign-in").

### 5.8 Scrolling
Every scroll area in the UI is one widget, `DragScroller`: `juce::Viewport`
with scrollbars hidden, one axis, and every way of moving it built in, so an
owner only picks the axis, whether the keys are its own (`Keys`) and how much
room to leave when it follows focus (`setFocusMargin`). There are no
scrollbars anywhere; the ways in are:

- **Wheel / trackpad.** A plain wheel pans a sideways scroller by the
  gesture's dominant axis, with the sub-pixel remainder carried between
  events (`core/Wheel`). JUCE's own remap takes `deltaX` whenever it is
  non-zero, and a mostly vertical trackpad gesture jitters a few sideways
  pixels of either sign, so it stutters back and forth until the gesture is
  big enough to read as purely vertical; it also rounds every event up to a
  whole pixel.
  **Burst ownership.** Panning moves content under the pointer, so a control
  that also takes the wheel can arrive under a cursor that has not moved.
  A burst therefore belongs to whatever was under the pointer when it began:
  the first actor claims it (`DragScroller::claimWheelBurst`) and the other
  side stands down for the rest of the burst (`wheelBurstOwnedByOther`).
  The wheel goes to the component under the pointer first and reaches the
  scroller only when that one passes it up, so a control that takes the
  wheel passes on what is not its own. See "Knob wheel" in §5.13 for the
  other half.
- **Drag, with any pointer** (`ScrollOnDragMode::all`). A finger or a mouse
  that moves 8px before release pans the content, with the viewport's own
  inertia; a shorter press is a click. JUCE leaves out one rule: once a drag
  has become a pan, the press it started with is spent. `juce::Button` would
  still fire on release, because for touch it counts "still over" by bounds
  and the content pans along under the pointer; so `Clickable` asks
  `DragScroller::panning()` on every drag and on release, lets go of the
  pressed state as soon as the pan begins and does not click
  (`TouchScrollTests`, driven through the peer). Controls that drag for
  themselves set `setViewportIgnoreDragFlag`, so a drag on them never pans
  the page and the gaps around them do: knobs, EQ dots and faders, gallery
  tiles (a drag sorts), the preset browser's grips, and text fields (a drag
  selects text). Gallery tiles make one exception: a quick, mostly sideways
  touch swipe (the drag distance within `GalleryTile::kFlickMs`) clears the
  flag mid-gesture and the lane pans from the press; a slower drag sorts.
  Mouse drag is included because it is the only pointer affordance left
  where the pointer has no wheel and no touch: a mouse without one, or a
  touchscreen the OS hands the plugin as a mouse. Raspberry Pi OS's labwc
  does that by default (`<touch mouseEmulation="yes"/>`; the "Multitouch"
  switch in Screen Configuration turns it off and the finger arrives as
  touch), and a Windows or Linux tablet may too.
- **Keys**, as a browser scrolls a document: arrows a line
  (`DragScroller::kKeyLineStep`), Page Up / Down a page less a line, Home /
  End to the ends (`DragScroller::scrollByKey`; a key at an end is still
  spent, a page that fits takes none, Space, Enter, cross-axis and modified
  arrows are never the scroller's). With a control focused the key bubbles
  up from it through `DragScroller::keyPressed` to the nearest enclosing
  scroller whose keys are its own. With nothing focused it comes through
  `PluginRoot::FocusPolicy` to `PluginRoot::frontScroller()`: the screen in
  front's main scroller (Settings' page, the browser's results, the chain
  lane or an open block's detail column; none under a modal, the tuner or
  sign-in). `juce::Viewport` scrolls from keys only with a visible
  scrollbar, hence the widget's own. Popover lists (`SelectField`,
  `ModelSelect`, `PresetBar`, the filter menus) are `Keys::none`: the popover
  walks the rows with the arrows and the list follows the focused row.
- **Focus follow.** A `DragScroller` listens for keyboard focus and reveals
  the focused control with its margin (`DragScroller::reveal`, from
  `FocusChangeListener`): a Tab stop below the fold, a tile moved with the
  arrows, a popover row walked to. For a control inside a nested scroller
  (a knob in a lane on a page) the outer one aims at the part the inner one
  shows, not at the control's far-off spot.

Fades are painted over the viewport by the owner: `paint::edgeFades` at the
sides of a horizontal lane, `paint::scrollFades` at the top and bottom of a
vertical list while there is content past that edge (the browser's results,
the model picker's list, the preset browser), in the colour of the surface
the rows slide under.

What a mouse reveals on hover (the tile's power / swap / trash strip, the
routing dots in the stereo gaps) has to stay up for a finger, which can't
hover. That is `Services::pointer`, decided at run time rather than per
build, because a Windows or Linux tablet runs the desktop build and a
convertible is both in one session. iOS and Android are touch throughout. A
desktop build seeds from the hardware where the OS can say (Windows: an
integrated touch digitizer and slate mode) and then follows the last press
or wheel turn (`PointerTracker`, a root mouse listener beside
`HintTracker`): the first touch turns the affordances on everywhere, the
next mouse click or scroll turns them off again. Moves are deliberately not
consulted: JUCE synthesises mouse-source moves
(`Component::sendFakeMouseMove` on any relayout under the pointer, the
peers' pointer-leave handling), and on a tablet those arrive mid-gesture and
would read as a mouse. Views that carry such an affordance listen
(`ToneTile`, `GalleryLane::RoutingGap`). The hint copy stays compile-time
(`design::kCoarsePointer`): its touch wording is more than a word swap in
places, so a desktop build with a finger on it reads the desktop copy.

### 5.8a Keyboard focus and accessibility
Nothing is focused by default, as in a browser. When the plugin window is
in front, `NativeEditor::keyPressed` forwards unhandled Space and Enter
to the host.

- **The rule**: keyboard focus belongs to the keyboard user. Nothing a
  mouse or a finger does leaves a control focused, so the host keeps its
  keys; whatever opens from an already-focused control (a screen, a menu,
  a dialog, a type-in field) takes the focus and hands it back on close.
  The shared pieces are in `widgets/Accessible.h` (`a11y::FocusReturn`,
  `a11y::focusFirst`, one `a11y::handler` built from a `Spec`).
- **Pointer presses** leave buttons, knobs and gallery tiles unfocused
  unless they already have focus. Text fields can take focus on click; a
  field a click opened (a knob's type-in, a preset rename) leaves nothing
  focused when it closes.
  `FocusPolicy::mouseDown` releases an existing plugin focus when the
  pressed component is outside the focused control's line of ancestry.
  For example, clicking a knob after tabbing to a gallery tile releases
  the tile so that Space reaches the host.
- **Screen-reader actions** can explicitly focus a control. Accessible
  button presses and toggles focus the button, and accessible knob value
  changes focus the knob.
- **Tab / Shift+Tab** walks the controls. JUCE ignores Tab
  with nothing focused, so `PluginRoot::FocusPolicy` listens on the window's
  component and enters the order at either end (focus resting on a
  standalone `DocumentWindow` counts as nothing). Tab order is JUCE's
  (top-to-bottom, left-to-right per parent). While the Settings takeover is
  up (and no modal over it) Tab enters its cycle instead: `SettingsScreen` is
  a keyboard focus container, since the chrome it covers is still showing
  to JUCE and must stay out of reach. Every scroller scrolls each stop into
  view (5.8).
- **Escape** closes the front screen when the plugin window receives the
  key, including after a mouse open leaves no control focused. This covers
  Settings, the tuner, the sign-in screen, the tone browser and an open
  block detail. Dialogs, popovers and text fields handle Escape first.
  On the main screen, Escape clears ordinary plugin focus or falls
  through if there is no focused control.
- **Screen focus** can follow existing plugin focus into the tone browser
  and return to the opener on close. Opening the tuner focuses its reading
  if the active editor already holds focus. Closing it returns focus to
  the tuner button if focus was inside the tuner. A MIDI toggle leaves
  focus with the DAW when the DAW owns it.
- **With a control Tab-focused**: Enter presses a button (`juce::Button`);
  Space is not taken by buttons and still reaches the host. Knobs take the
  arrows (Shift: fine), Home/End and Enter (type-in editor); a chip takes
  Backspace/Delete as its ×; the paginator takes Left/Right; a gallery tile
  takes Enter to open, Shift+F10 for its menu, and Space + arrows for
  keyboard sorting (5.9). Space/Enter drops the moving tile; Escape cancels.
  A text field takes everything.
- **Period / comma** move between the named groups of controls
  (`widgets/AccessibleGroup.h`) once a control has focus. With nothing
  focused they are the host's, like every printable key; so are they in a
  text field, a menu or under a dialog.
- **Popovers** take focus on open and are their own focus container.
  Tab and arrows walk the rows and scroll them into view. Enter picks.
  Closing restores the focused opener when available. If the keyboard
  moved into a row after opening, focus can return to the anchor.
  A mouse-only visit from an unfocused anchor leaves it unfocused.
- **Focus rings**: buttons and tiles draw none (the design has none for
  now), so the keyboard path is for screen-reader users first. The EQ
  graph, chips and faders and the clip LEDs draw one, on keyboard focus
  only: a click never focuses them, so a pointer user never sees it.
- **Advanced panels**: Shift+F10 and the Windows Applications key open
  Gate, Pitch, Spread/Align and Match panels from their focused controls.
  Escape restores the exact opener even when the panel is anchored to
  another control. Windows delivers Applications through key-state
  callbacks. The Match panel holds buttons only (REF, A, B), so it is a
  menu to a screen reader and Tab walks it in reading order.
- **Toggle state**: text toggles and segmented controls expose checked
  state through JUCE toggle-button accessibility handlers. Spread/Align
  transfer focus to the replacement switch when their layout collapses or
  expands, and announce the new on/off state. An effect group stays visible
  while its power control has keyboard focus, then follows its view setting
  once focus leaves.

Screen readers get JUCE's accessibility tree with these names and roles:
`Clickable` reports a button (checkable when toggleable) named by
`setTitle()`, else the button text, else the component name, else the lead
of its help hint (`help::lead("Undo: ...") == "Undo"`), with the full hint as
help; `Knob` a slider valued in display units ("-3.2 dB", settable); the
paginator a slider "Page 3 of 12"; tiles a button named by the tone; text
fields are named by their placeholder; popovers are `popupMenu`s named after
their anchor, modals `dialogWindow`s named by their heading. Meters, LEDs,
avatars, artwork, badges and busy overlays are `setAccessible(false)`.
Status that only paints elsewhere is spoken through `help::announce()`
(`AccessibilityHandler::postAnnouncement`): toasts, banners as they show,
browser results ("12 tones, page 1 of 3"), nothing found, fetch failures.
On Windows, stock JUCE speaks these itself through SAPI in-process whenever
`UiaClientsAreListening()` is set, a machine-wide flag any UIA client
(Chromium/Electron apps, Magnifier, Game Bar) flips on, so users with no
screen reader would hear a voice from the plugin. The `T3K_UIA_ANNOUNCE` patch in
the root `CMakeLists.txt` raises a UIA notification event instead, so only an
actual screen reader reads them.

Custom knobs notify `valueChanged` after their stored value changes, including
host updates. Power/link/armed icon buttons and parameter text toggles expose
their actual checked state; the shared handler offers a toggle action only
for toggleable buttons. Preset search and the model picker's capture search
are not focused by a click that opens them (the host keeps its keys; the
preset browser's field is when the keyboard opened it), highlight the first
match of a query (else the current item), move that highlight with Up and
Down, speaking the row, and load it on Enter; both
announce their result count after typing settles, preset selection
announces the preset name (model preparation can still be
pending), and the preset bar exposes the current name. Gallery tiles support
Enter to open and Shift+F10 to reach local-file loading; keyboard sorting
announces pickup, position, completion and cancellation. None of this
alters painting or layout. Verify spoken feedback with NVDA in both Standalone
and a VST3 host: unit tests verify semantics and keyboard routes, not speech.

Audio-settings dropdowns expose their labels and current values as combo boxes.
Enter, Space, arrow keys or F4 open the options; arrows move through them,
Enter selects, and Escape cancels and restores focus. Unchanged device polling
preserves option focus, and audio-device errors are announced to screen readers.

Chain state transitions announce model loading, completion and failure for
online tones, local files and preset blocks. Repeated polling and parameter
changes stay quiet. Gallery descriptions include lane, position (including
add-tone slots), enabled/bypassed state and loading state. Space picks up a
focused tile; Left/Right move it, Up/Down change stereo lanes, Space/Enter
drop it, and Escape cancels. Focus follows the block through lane changes,
commit and cancellation. These routes are covered by live-window tests.

Update and connection dialogs expose their complete messages, contain
Tab/Shift+Tab, and dismiss with Escape. While the editor has the keyboard,
focus rests on the dialog itself, never on one of its buttons: a screen
reader reads the dialog, Tab enters its controls, and Space and Enter keep
reaching the host until the user has Tabbed to a button (an update notice
appearing mid-session must not turn the transport key into "Download").
The update's Close/Escape action snoozes the notice for one day.
Closing restores the opening control if it still exists. Rich message text is
readable, and inline links have keyboard targets without changing painting.
Preset text fields dismiss their popup on Escape; context menus and native
file pickers restore their surviving opening control. Sign-in status remains
available as the screen's description after its announcement has finished.

For manual checks in the actual Standalone/VST3, launch the app or host with
`T3K_DIALOG_PREVIEW=1` in that process's environment. With focus inside the
editor, Ctrl+Alt+Shift+U opens a sample update notice, O an offline dialog,
and S a secure-connection dialog. Preview buttons never download updates,
retry network calls or persist snoozes. Escape closes the sample. Normal
launches leave these shortcuts disabled. On Windows/REAPER, enter the plugin
window with F6 before using the shortcuts; verify NVDA speech and focus return
manually. Tests exercise the same components and simulated host entry, not
REAPER's native F6 handoff or NVDA's spoken output.

Tests: `--selftest` runs the naming rules and each control's keys
(`AccessibilityTests`) and the whole focus policy in a real window
(`FocusPolicyTests`: keys and presses through the peer), the Settings
page's keys and Tab cycle (`SettingsKeyboardTests`), and every scroll
surface in the app, each in its own scenario in a real window, against the
same list: wheel, mouse drag, finger (where the platform has a touch
source), keys with nothing focused, keys from a focused control, and focus
follow to the far end (`ScrollSurfacesTests`: the chain lane, a block's
detail column, the Settings page, the browser's results and filter chips,
the preset browser's rows, a select field's rows; plus a drag on a tile
sorting and a drag across a text field selecting, with the surface around
each staying put). `--capture` audits every scenario for Tab stops without a
name (`drive::unnamedFocusables`) and fails the run on any.

### 5.9 Gallery drag and drop
`ChainView` runs the drag (`TileDragHost`): a press that moves past the
drag distance lifts a ghost of the tile into the overlay layer, the lanes
reflow live from optimistic local state, and the drop commits through
`ChainStore`. Alt/Option held at the drop duplicates instead of moving. OS
file drops onto tiles use `FileDragAndDropTarget`.

### 5.10 Hints
Components call `setHelpText()` (JUCE built-in). `HintBus` listens to root
mouse-move, walks from the hit component up to the first non-empty help text
and publishes it. `pin()`/`unpin()` hold a hint for the length of a drag.

### 5.11 Meters
`MeterStore` polls `backend.getMeterLevels()` on the `UiClock` tick,
quantises, holds the clip latch and CPU EMA, and notifies only meters whose
value changed. `DbMeter` and `DotMeter` paint from cached values.

`UiClock` is the single 30 Hz heartbeat behind every UI-side poll (meters,
`SpectrumFeed`, `TunerFeed`, `ChainStore`'s revision check, the channel
picker's input levels). One tick means every poll and the repaints it causes
land in the same frame, and the message thread wakes once per period instead
of once per poller. It runs only while something is subscribed and idles at
4 Hz while `NativeEditor::isShowing()` is false (minimised window, hidden
editor), so a hidden UI costs no polls, parsing or painting.

### 5.12 Chain state
`ChainStore` fetches the chain when its revision moves (the `UiClock` tick
checks `getCurrentChainRevision()`), plus a 1 s fallback poll; parses `var`
into `ChainState` structs once; keeps an optimistic local reorder during
drags; and gates re-layout on `revision`.

The faceplate's input-mode button reads `inputMode` (`stereo` / `dual` /
`left` / `right`) and the processor-derived `dualMonoActive` flag. The menu
is built per open: a mono chain offers Stereo SUM (L+R) / Stereo Dual Mono
(L&R) / Left / Right, stereo chains offer Stereo / Left / Right (a stored
`dual` displays as Stereo there), and a branched chain drops both stereo
feeds. `dualMonoActive` (mode is dual, chain is mono, source and rig are
stereo) is what shows Bal and Auto Balance, dims the Spread group with its
own reason and splits the output meter; the UI never re-derives it from the
flags. `MockBackend:: setInputMode` mirrors the derivation so the testbed's
`chrome-dual-mono` scenario and the `Faceplate dual mono` self-test see the
same state.

An IR block's card shows how the IR runs: the processor reports `irImage` per
loaded IR block (`stereo`, or `mono-user` / `mono-file` / `mono-nam-after` /
`mono-stereo-chains` / `mono-dual-mono` / `mono-output`) by the audio loop's
own rule, and `stereoIrActive` for the chain, which splits the output meter.
The glyph is a button only for `stereo` and `mono-user`
(`setBlockIrStereo`). While it shows stereo the card's Out meter splits too
(`outLR` in the meter payload). Spread on/off does not bump the chain
revision, so the card reads the `spreadEnabled` parameter itself and shows
mono with Spread as the reason. That holds for Spread after the chain
only: placed Pre (`spreadPre` in the chain state, set through
`setSpreadPre` from the Spread panel's PRE button) it is upstream of
the IR and takes nothing from it. Views derive what is on the output bus
from one function, `outputImage` (`model/ChainState.h`).

The loudness match group (`views/MatchGroup`, design in
[`loudness-match.md`](loudness-match.md)) reads two fields of the chain
state: `matchReference` (LUFS, absent until one is set), which decides
whether its Auto Match button takes a reference or levels to one and is
what the deck's reading shows, and `compareSlot` (`a` / `b`), the rig the
deck's A | B cells show. `compareSlot` is where the rig is heading: while a
flip is still building its engines it already names the other slot, so the
cell of the rig still playing is the one that calls the flip off. The trim
and its power are parameters (`matchTrim`, `matchEnabled`). The two
measurements run through `AutoMeasure` like Auto Balance, and share one
native window, so arming one stands the other down; `MockBackend` holds a
window open until a test or a drive finishes it (`finishMatchMeasure`,
`timeOutMatchMeasure`, `disturbMatchMeasure`, `setMatchReady`). The group
shows like the gate and pitch groups (Plugin Settings → Show Loudness
Match, or a powered trim); the `chrome-match-deck` scenario and the
`Loudness match` self-test cover it.

### 5.13 Parameters
Faceplate knobs and toggles bind via `juce::ParameterAttachment` to
`backend.parameter(id)`. `MockBackend` owns a minimal `juce::AudioProcessor`
with the same parameter ids so attachments behave identically in the testbed.

**Knob wheel.** `Knob` also takes the scroll wheel, over the face only (the
label slot stays a tap target for the type-in editor) and never while the
editor is open or a drag holds the value. What it does not take (off the
face, a sideways gesture, a burst the lane began) it passes up. One click
moves what one arrow key moves (1 % of the range), and a forward turn (away
from the user) raises the value, as this knob's drag and arrow keys do; the
OS's natural-scrolling flip is undone (`isReversed`, as `juce::Slider` does),
so the knob follows the hand. Shift divides by 8, the same rule as a drag and
as the EQ curve's handler. A detented knob (`Options::steps`) steps exactly
one detent per click and carries fractional clicks, so a slow trackpad
gesture still lands on a detent. Inertial events are ignored: momentum
outlives the finger, and a value that creeps after release is a bug.

One click is `wheel::kNotchPixels`: `WHEEL_DELTA` (120) through JUCE's
0.5/256 page scaling, i.e. 120 px. So `kWheelSensitivity` is `kKeyStep / 120`,
not a hand-picked fraction. That is a Windows click: an X11 click is a little
under one notch (100 px) and a slow macOS click a sixth of one (20 px), so
those take more clicks.

A burst of wheel events is one host gesture (`beginGesture` on the first,
`endGesture` ~250 ms after the last) so automation records one point, not one
per tick; inbound echoes are ignored for the whole burst, as they are mid-drag.
Inside a scrolling lane the burst belongs to whatever was under the pointer
when it began (§5.8), so a knob there edits without the lane panning, and a
pan never edits a knob it slides under the pointer.

### 5.14 OAuth in the system browser
`Tone3000Session::login` runs the authorization-code flow with PKCE
(`services/OAuth`):

1. Generate the PKCE verifier/challenge (`juce::SHA256`, base64url) and
   `state`.
2. Start `LoopbackServer` on `127.0.0.1:0` (ephemeral port): a
   `StreamingSocket` accept loop on its own thread, which answers the single
   GET with a short "You can return to TONE3000" page, then stops.
3. Open the authorize URL with `redirect_uri = http://localhost:{port}/`
   (localhost is auto-allowed for the publishable key) through
   `launchInDefaultBrowser`.
4. `AuthFlow::Phase::leaving` shows the `SignInScreen` with its Copy Link
   and device-flow fallbacks. The callback moves the flow to `returning`,
   the code is exchanged for tokens, and the login's intent decides where
   the user lands; `canceled=true` returns to idle.
5. Closing the editor stops the listener; a stale callback is ignored by
   `state` mismatch.

The screen, the fallbacks and the iOS AUv3 path are described in the UI
README, "Sign-in".

iOS runs the same flow with one substitution: step 3's
`launchInDefaultBrowser` becomes an `ASWebAuthenticationSession` sheet
over the app (`services/WebAuth`, `webauth::Sheet`; a header-only no-op
off iOS). App Store review rejects a sign-in that hands the user to Safari
(Guideline 4), and this is Apple's API for the case. The sheet is a
browser, so the loopback redirect and the rest of the flow are unchanged;
`handleCallback` dismisses the sheet once the redirect lands. The sheet's
own completion only reports it closing without a redirect: the user's
Cancel abandons the flow (`cancelFlow`), a presentation failure sets
`browserProblem` and leaves the fallbacks up. No custom URL scheme is
declared and nothing new is registered for the publishable key. See
`docs/ios.md`.

### 5.15 Session and preferences
`UiPrefs` wraps a `PropertiesFile` in the same app-data folder
`ProcessorState.cpp` uses (own filename). It holds the view toggles, the
TONE3000 tokens and cached user, and the dismissed banners and update
notices. A sign-in's transient values (PKCE verifier, `state`) live on the
session, not in the file.

The file is one per machine user and shared by every host process (each
DAW, the standalone), which all hold their own in-memory copy. Instances in
one process share a single `PropertiesFile` (`NativeEditor::PrefsFile`).
Across processes each write is a merge under an `InterProcessLock`: reload,
apply the one key, save at once (autosave is off). `UiPrefs::sync()` exposes
the reload on its own and reports changed keys to listeners; `Tone3000Client`
calls it before refreshing and before giving up on a rejected refresh, so a
token pair another host rotated is adopted instead of clobbered or cleared.

### 5.16 Configuration
The repo-root `.env` (`.env.local` overrides, the configure environment
overrides both) is the single source of `T3K_PUBLISHABLE_KEY`,
`T3K_API_DOMAIN`, `T3K_UPDATE_NOTICE`. CMake parses it at configure time
into `T3kConfig.h` (`plugin/ui/NativeUi.cmake`); `.env.example` documents
the keys.

### 5.17 Build
Every non-`HEADLESS` build compiles `plugin/ui/**` and `createEditor()`
returns `NativeEditor`. `JUCE_WEB_BROWSER=0` everywhere: no browser engine,
no WebView2 or WebKitGTK dependency on any platform. `T3K_BUILD_UI_TESTBED`
adds the testbed app to the plugin build and registers its self-tests with
ctest; the testbed also configures on its own (`cmake -S plugin/ui/testbed`).

## 6. Component map (React → C++)

The key to the `port of ...` notes in the C++ headers: which React file each
component's layout came from. The React files are not in the tree.

| React | C++ (`plugin/ui/...`) | Notes |
| --- | --- | --- |
| `Plugin.tsx` | `views/PluginRoot`, `views/MainScreen` | screen switching, banner/hint choreography |
| `PluginHeader.tsx` | `views/PluginHeader` | |
| `Tone3000Logo.tsx`, `T3kMark.tsx` | `core/Brand` | vector paint |
| `PresetBar.tsx` | `views/PresetBar` (with its save and browse panels) | rename text entry, MIDI PC badge |
| `AccountMenu.tsx` | `views/AccountMenu`, `widgets/MenuRow` | avatar image, popover |
| `StereoModeToggle.tsx` | `views/StereoModeToggle` | |
| `AppBanner.tsx` | `views/AppBanner`, `services/Banners` | variants and their rules |
| `HintBar.tsx` | `views/HintBar` | |
| `Faceplate.tsx`, `KnobControl.tsx`, `KnobFace.tsx`, `KnobInner.tsx`, `knobScale.ts` | `views/Faceplate`, `widgets/Knob`, `widgets/KnobFace`, `core/KnobScale` | drag / fine / type-in / reset; touch variants |
| `SpreadControls.tsx`, `AlignControls.tsx` | `views/StereoImageGroup` | |
| `ImageDeckPanel.tsx` | `views/ImageDeckPanel` | |
| `ChainView.tsx`, `GalleryLane.tsx`, `GalleryBlock.tsx` | `views/gallery/ChainView`, `GalleryLane`, `GalleryTile`, `ToneTile`, `AddTile`, `GalleryGeometry`, `StereoPanRail` | drag and drop §5.9 |
| `TileMenu.tsx` | `widgets/ContextMenu`, `widgets/MenuRow` | |
| `ChainBlock.tsx`, `chainLayout.tsx`, `BlockInfoPanel.tsx`, `ModelSelect.tsx` | `views/block/BlockDetail`, `BlockCard`, `ToneMeta`, `BlockInfoPanel`, `widgets/ModelSelect` | |
| `BlockEqView.tsx`, `EqSliders.tsx`, `SpectrumBackdrop.tsx`, `eqMath.ts`, `eqShared.ts` | `views/block/BlockEqView`, `EditableChip`, `core/EqMath` | |
| `BlockLed.tsx`, `BlockMeter.tsx`, `DbMeter.tsx`, `meterColor.ts` | `widgets/BlockLed`, `widgets/EnergyGlow`, `widgets/DotMeter`, `widgets/DbMeter`, `core/MeterScale` | |
| `GearIcon.tsx`, `FormatBadge.tsx`, `AvatarFallback.tsx`, `RetryLoadBadge.tsx`, `LoadingDots.tsx` | `core/GearGlyphs`, `widgets/FormatBadge`, `widgets/Avatar`, `widgets/RetryLoadBadge`, `widgets/LoadingDots` | |
| `ToneBrowser.tsx` | `views/browser/ToneBrowser`, `Paginator`, `BrowserPrompt`, `widgets/BackLink` | The Select tone screen itself (search box, `FilterBar`, `FilterChip`, `FilterMenu`, `model/ToneQuery`) is native-only: see the UI README, "The tone browser" |
| tone3000.com's `AudioSearchModal.tsx` | `views/modals/AudioSearchModal`, `views/browser/AudioSearchField` (+ `services/AudioClip`, `model/AudioSearch`) | Search by audio over the public API (UI README, "Search by audio") |
| `TunerView.tsx` | `views/TunerView`, `services/TunerFeed`, `core/Pitch` | |
| `Settings.tsx` | `views/settings/SettingsScreen` (header, tabs, scroller), `views/settings/PluginSettingsPage` | Full-window takeover owned by `PluginRoot::openSettings` |
| `SystemSettings.tsx`, `InputChannelPicker.tsx`, `MidiInputsSection.tsx` | `views/settings/SystemSettingsPage`, `InputChannelPicker`, `MidiInputsSection` | Standalone only; `update()` mutates rows in place so open dropdowns survive polls |
| `MidiMapSettings.tsx`, `midiCatalog.ts` | `views/settings/MidiMapSection`, `core/MidiCatalog` | `LearningRow` instances persist across rebuilds to keep the typed CC draft |
| `controls.tsx` (FieldRow, ToggleRow, RadioOption, SettingsGroup, TipRow, PillToggle, SegmentedControl, SelectField, AlertCard, ...) | `widgets/form/*` (`FormItem`/`FormStack` layout, `FormRows`, `FormControls`, `FormText`, `SelectField`, `AlertCard`, `FormStyle`), `core/Alerts` | One widget per React control; fractional heights per §5.4 |
| banner copy reused inline in settings | `views/settings/InlineBannerAlert`, `views/settings/InlineChrome` (LITE/FULL chip, inline icons) | Same `BannerRule`s as the top banner |
| `UpdateNotice.tsx`, `ConnectionModal.tsx`, `OAuthOverlay.tsx`, `Toast.tsx` | `views/modals/UpdateNotice`, `views/modals/ConnectionModal`, `widgets/ScrimMessage`, `views/ToastView` | on `widgets/ModalLayer`; remote HTML via `core/RichText` (`Html::toRichText`, formatting tags only). Sign-in is a page, `views/SignInScreen`, not an overlay |
| `ChromeIconButton.tsx`, `ChromeTextButton.tsx`, `IconButton.tsx` | the widgets of the same names | |
| `chain.ts`, `tone.ts`, `audioDevice.ts`, `midiMap.ts` | `model/ChainState`, `Tone`, `AudioDeviceState`, `MidiMapState` | |
| `theme.ts`, `helpText.ts`, `labels.ts`, `formatCount.ts`, `timeAgoShort.ts` | `core/Theme`, `core/Help` (+ `services/HintBus`), `core/Labels` | |
| hooks (`use*.ts`) | the store or service of the matching name in `services/` (`useChainState` → `ChainStore`, `useMeters` → `MeterStore`, `useToneSession` + `useT3kSelect` → `ToneSession` / `Tone3000Session`, `useConnectionGate` → `ConnectionGate`, `useUpdateNotice` → `UpdateCheck`, `useParameter` → `ParamBinding`) | see §3 |
| `tone3000-client.ts` | `services/Tone3000Client`, `services/OAuth` | |

## 7. Testbed and verification

The testbed (`plugin/ui/testbed`) is the UI's own tool: it renders
`PluginRoot` over a fixture-driven `MockBackend` and `MockSession`, and
captures are diffed against earlier captures (before and after a change).
Commands and workflow are in the UI README; in outline:

- `UiTestbed --capture <outDir> [--ref <beforeDir>] [scenarioFilter]` builds
  `PluginRoot` over `MockBackend` for each scenario, applies its drive steps
  (open settings, select block, hover, ...), snapshots at 2× and writes
  `<id>.png`; with `--ref` it also diffs each against the same id in an
  earlier run.
- `UiTestbed --scenario <id>` opens the window for interactive poking.
- `UiTestbed --compare <before.png> <after.png> [diff.png]` prints the global
  mismatch %, the densest 64px tile (a shifted control is invisible in the
  global figure but fills its tile) and writes a diff image.
- `UiTestbed --selftest` runs the `juce::UnitTest` cases in
  `testbed/SelfTests.cpp`: the pure logic a screenshot can't pin down
  (HTML → rich text, wrapping, version compare, the connection gate's state
  machine, tuner math, PKCE / callback parsing, the loopback server, token
  refresh and 401 retry, pagination) and the focus, keyboard, scrolling and
  accessibility behaviour in a real window (§5.8, §5.8a). CI runs it through
  ctest next to the DSP tests (`-DT3K_BUILD_UI_TESTBED=ON`).
- `--bench` runs the UI under a synthetic load (moving meters, spectrum,
  tuner, scripted drags and scrolls) and reports CPU, paint rate, repainted
  area, stalls and memory per phase.
- Drives behave like a user: `click` scrolls the target into its viewport
  first (`drive::scrollIntoView`), and controls are found by their help text.
- `testbed/fixtures/scenarios.json` is the scenario table: one mock backend
  state per screen, plus `hasDrive` for the ones that need interaction to
  reach. It is edited in place; a new screen gets a new entry.

Text and JPEG artwork rasterise identically run to run on one machine, so a
before/after diff on the same machine is exact. Font rasterisation differs
between platforms; positions do not.

## 8. Networking edge cases (must all survive)

- Token refresh on 401 with single-flight refresh; logout on refresh failure.
- Expired/missing session while offline: keep cached user, show offline UI.
- Login flow: cancel from tone3000, invalid `state`, exchange failure →
  error state with Retry; a `browse` intent lands in the tone browser.
- Tone load: model list fetch fails → retry badge; download failure per
  block; cancelled by user; block replaced mid-load (sequence guard).
- Browser: pagination race (older page arriving after newer), taxonomy
  lookups superseded by a newer one (`AsyncScope::reset`), a profile filter
  parking the catalog-only controls without losing their values, the
  screen's state (`BrowserState`) surviving a trip back to the chain,
  favourite toggle optimistic + rollback, offline banner, empty states,
  avatar/artwork 404 → fallback glyph.
- Connection gate: probe cadence, exponential backoff, "Retry" affordance,
  standalone vs plugin differences.
- Update check: opt-in flag, `X-Device-Id`, `X-Plugin-Version`,
  `X-Plugin-Platform`, dismissed-version memory.
- Editor closed mid-request: no callbacks into destroyed components.
- Preferences across processes: `UiPrefs` keys keep the names the web UI
  used, but nothing reads a webview's `localStorage`, so the first run after
  a web-UI build starts with an empty preferences file (one sign-in, default
  toggles). Plugin state, `preferences.settings`, presets and the model
  cache carry over as they are.
