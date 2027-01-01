# Android build

The Standalone app on Android tablets and phones: the same C++, the same JUCE
UI and the same DSP as every other platform, with the iPad app as the
reference for how it behaves. Android code is gated `#if JUCE_ANDROID`; the
UI's touch ergonomics come from `design::kCoarsePointer` (on for iOS and
Android, see `docs/ios.md` § Touch adaptation), and the editor takes the
iPad's fixed full-screen path (`NativeEditor`'s kiosk mode).

- Android 9 (API 28) and later, arm64-v8a.
- Tablets and phones (`supports-screens` excludes small screens). On displays
  with a short edge below 600 dp, the chain is shorter, the preset controls
  are larger and block details scroll. Hints start off on phones. You can
  turn them on in Settings. The editor picks its layout when it opens. On a
  foldable, reopen the app to switch layouts after folding or unfolding.
- Landscape, either way up (`sensorLandscape`). The app targets API 36 and
  sets `PROPERTY_COMPAT_ALLOW_RESTRICTED_RESIZABILITY`, without which large
  screens ignore the orientation lock.
- The Standalone only. Android has no plugin format that hosts load (no
  counterpart to AUv3), so there is no plugin build.

## Build

Android Studio provides the JDK and the SDK. From its SDK Manager (or
`sdkmanager`), install the versions `android/app/build.gradle.kts` pins:

```sh
sdkmanager "platforms;android-36" "ndk;27.1.12297006" "cmake;4.1.2"
```

Put the publishable key in the repo-root `.env` (see the root README); the
native configure reads it. Then open `android/` in Android Studio, or:

```sh
./script/android-dev.sh build     # debug APK
./script/android-dev.sh release   # release APK
```

The debug APK is `android/app/build/outputs/apk/debug/app-debug.apk`. A debug
build compiles the native code as RelWithDebInfo: the DSP has realtime
deadlines that an unoptimized build misses.

### Release builds

A release build is signed when the environment names the Play upload key,
and comes out unsigned (not installable) otherwise:

| Variable | Holds |
|---|---|
| `ANDROID_UPLOAD_KEYSTORE` | path to the keystore file |
| `ANDROID_UPLOAD_KEYSTORE_PASSWORD` | the keystore's password |
| `ANDROID_UPLOAD_KEY_ALIAS` | the key's alias in it |
| `ANDROID_UPLOAD_KEY_PASSWORD` | the key's password |

The **Build Plugin** workflow (`.github/workflows/build.yml`) has an
`Android` job that builds two files and uploads them as one artifact: the
release APK, which installs directly, and the app bundle (`.aab`), which is
what Play takes. It signs both from four secrets: the three variables above
that are not a path, and `ANDROID_UPLOAD_KEYSTORE_BASE64`, the keystore file
base64-encoded. The build number (`versionCode`) is the workflow's run
number, so every run can be uploaded to Play. Running the workflow with
**What to build** set to `android` runs this job alone.

Play re-signs what it distributes with its own app signing key; the upload
key only proves a bundle came from this project.

## Install and log

```sh
./script/android-dev.sh install
./script/android-dev.sh run
./script/android-dev.sh log       # the app's own log (debug builds)
./script/android-dev.sh logcat
```

A USB audio interface takes the tablet's USB-C port, so adb runs over Wi-Fi
while one is plugged in: Developer options → Wireless debugging, pair once
with a pairing code, then connect to the address on the Wireless debugging
screen (the two ports differ, and both change when Wireless debugging
restarts).

```sh
./script/android-dev.sh pair <ip>:<pairing port> <code>
./script/android-dev.sh connect <ip>:<port>
```

### Microphone permission

On a fresh install with no USB interface, deny microphone access. The editor
should open without a second prompt and report no input. Exit with Back,
reopen the app and grant access. Check that the default input opens without
selecting a device in Settings. Change the buffer size and verify that it
survives another launch.

Repeat with a new test profile, this time changing the buffer size while
access is denied. Grant access on the next launch. Both the input and the
selected buffer should be active. Select **No input device** and relaunch.
The app should keep that choice.

## How the build fits together

- `android/` is a Gradle project whose `externalNativeBuild` runs the repo's
  root `CMakeLists.txt` with the NDK toolchain and builds
  `TONE3000_Standalone`. `cmake/Platform.cmake` turns that into
  `T3K_ANDROID` (and keeps desktop Linux's X11, JACK, curl and FreeType
  rules on `T3K_LINUX`).
- `cmake/Android.cmake` is everything Android adds to the plugin target: the
  library is `libjuce_jni.so` with default visibility (JUCE's Java glue loads
  it by that name and looks up `juce_CreateApplication` in it), the
  `JuceActivity` natives JUCE compiles only on request, the JNI helpers, and
  USB Direct.
- JUCE's Java glue is compiled straight from `libs/juce` as Gradle source
  directories. The configure step patches one of those files, so Java
  compiles after it.
- Factory presets are APK assets; `PresetManager` copies them to app storage
  the first time it needs them.
- `cmake/patches/juce-android-http.patch` fixes JUCE's Android HTTP backend,
  which sends no POST body (sign-in's token exchange is a POST).

## Local models and backups

Open a tile's menu and choose **Load File** for one A2 `.nam` model or
one `.wav` impulse response. **Load Folder** opens a multi-select picker.
Choose the files themselves, up to 300 files and 50 MiB per file. Use one
format per selection. The app sorts the models by name, so Amp 2 comes
before Amp 10.

Android may show other file types because some providers do not recognise
`.nam` or `.t3kpreset`. TONE3000 checks the selected names and reads through
the permission Android grants for those documents. It needs no general
storage permission. A slow provider can finish after you switch presets.
If the rig or destination changed, choose the files again in the new rig.

In **Plugin Settings**, choose **Export Presets** and save the ZIP in
Files. Wait for **Presets exported** before moving it. If the provider
fails, a partial file may remain. Discard that copy and retry with a
new name. **Import Presets** accepts a ZIP or individual `.t3kpreset`
files.

### Tablet smoke test

1. Pick a NAM and a WAV separately from Downloads. Repeat with a cloud
   provider. Confirm each block loads and plays after reopening its preset.
2. Select two models in reverse order. Verify natural ordering. Cancel
   another pick and check that the rig stays unchanged.
3. Switch presets by MIDI while Files is open and again during a slow
   read. Neither selection should modify the destination preset. Repeat
   with a knob adjustment instead. The selection should load.
4. Export to a new ZIP and import it into a clean test profile. Check the
   embedded NAM and IR offline. Test a refused write and verify that no
   success notice appears and a new export can start.

## Saved state

The signal chain on screen is written to the settings file each time the app
leaves the foreground (`StandaloneStateAutosave`, as on iPad) and read back at
launch. Android ends an app without telling it, and JUCE's Standalone
otherwise saves only when a desktop window closes.

## Audio

Two device types: JUCE's Oboe (AAudio) for everything Android routes, and
**USB Direct** for USB audio interfaces. USB Direct takes the interface from
Android and streams it with a userspace USB Audio Class driver
(`plugin/usb/`, plain C++ with its own GoogleTest suite,
`script/test-usb.sh`), so audio bypasses the Android audio stack.

### What USB Direct runs

Any class-compliant interface (UAC1 or UAC2, full or high speed) with a
linear PCM playback stream and a capture stream of 16, 24 or 32 bits, up to
32 channels each way, at 48 or 96 kHz. `plugin/usb/StreamPlan` reads that
from the descriptors: per direction it takes the deepest PCM altsetting that
runs at the rate and whose packets (at most 1 ms apart) hold it, and from
the bus speed and each endpoint's interval works out the packet cadence.
It then starts the device the way Linux's `snd-usb-audio` does: UAC2 reads
the rate of the clock source the terminals lead to (through a clock
selector's current pin) and sets it only if it differs, before selecting
the altsettings; UAC1 selects the altsettings, then sets each endpoint that
has the rate control. Once the device is held, a UAC2 clock source's own ranges narrow
the rates offered.

44.1 and 88.2 kHz are not offered: their packets carry a fractional number
of frames, which the stream's whole-frame cadence does not do. An interface
with only one direction, or only a vendor-specific protocol, is left to
Oboe. An open that fails logs the reason with the interface's descriptors.

### Holding the interface

`UsbDirectBridge.java` finds the interface (the first attached device with
an AudioStreaming interface), sees to access, and opens the connection;
everything else happens in native code on that file descriptor
(`plugin/usb/android/UsbfsTransport`).

Android gives an app access to a USB device one attachment at a time. The
activity is declared as a handler for devices with an AudioStreaming
interface (`res/xml/usb_audio_devices.xml`), so when one is plugged in
Android asks whether to open TONE3000 for it, and with "always" ticked
gives access from then on without asking, opening the app if it is not
running. An interface that was attached before the app started is asked
about once, by the app, when the activity comes to the front.

The kernel runs all of a device's audio interfaces (control, streaming,
MIDI) as one sound card, bound through the AudioControl interfaces, and
loses the whole card when the first of them is taken. So USB Direct takes
every audio interface when it opens, keeps them across a change of buffer
size or sample rate, and on close unbinds them all and has the kernel bind
its driver again: the interface is an ordinary Android audio device the
moment USB Direct lets go, with no replug. An app that is killed while it
holds the interface leaves it with no driver; the activity puts that right
as it starts, before any audio opens.

### Coming back to USB Direct

The driver the user last picked is kept in the settings file
(`t3kAudioDriver`). When it is USB Direct, `StandaloneAudioSettings` reopens
it once an interface is attached and the app has access to it: as the app
starts, and later whenever `UsbDirectBridge` reports one ready (plugged in,
plugged back in, or the access prompt answered). Without an interface the
app runs on Oboe and the choice stands.

A crash guard keeps a driver that crashes on some interface from crashing
every launch. Each switch to USB Direct first drops
`TONE3000-usb-direct-open.tmp` beside the settings file, and removes it
once the app has stayed up five seconds with USB Direct open. If the file
is still there when it is time to reopen, the app stays on Oboe, forgets
the choice and logs one line; picking USB Direct in the settings tries
again.

### Threads

USB Direct runs on two threads. The pump reaps and resubmits 1 ms
isochronous URBs and does nothing else; the DSP thread runs the chain in
blocks of the selected buffer size (32 to 2048 frames, 128 by default).
`plugin/usb/DspBlockQueue` joins them at a fixed delay of two blocks and two
URBs, so any buffer size works over the same 1 ms transfers. A block that
misses its deadline leaves a gap, faded out and back in over 32 frames;
starting and stopping ramp the output in and out over 10 ms.

Both threads are realtime. Android grants `SCHED_FIFO` only to the callback
threads of AAudio fast tracks, so `plugin/android/AudioThread` borrows one per
thread: a silent stream on the built-in speaker (the USB output Android still
lists is the device USB Direct holds) whose first callback runs the thread's
body. A device with no built-in speaker, or one that grants no fast track,
gets an ordinary thread at the highest priority an app may ask for. The pump
keeps the priority the audio service gives; the DSP thread steps one below
it, so a long block never delays a URB. The DSP thread also runs in an ADPF
performance-hint session (API 33+) asked to finish each block in half its
period.

On a big.LITTLE CPU a block takes two to three times as long on an
efficiency core, and a parallel section waits for its slowest thread. The
DSP thread and the DSP worker pool keep to the performance cores: those with
at least half the largest `cpu_capacity`, or the top two tiers where that
would leave a single core. A CPU whose cores are all alike is left to the
scheduler. Android resets a thread's affinity whenever the app changes
scheduling group (to the background and back), so each thread checks its
mask every cycle and sets it only when it has changed. There is one worker
per performance core beside the audio thread; workers and IR tails run at
`nice -19`.

### Staying in time

Six 1 ms URBs stay queued on each endpoint: the tablet's host controller can
report completions 4 to 5 ms apart while its cores wake from deep idle, and
a playback URB resubmitted after the queue has drained misses its period on
the wire. usbfs does not report the frame a URB went out in, so a lost
period is told from the two directions' completed URB counts, and a pump
that was away for longer than the queue covers counts as one outright.

What playback sends follows the device's clock, never the host's:

- With an explicit feedback endpoint, exactly what the device asks for. The
  value's unit is learned from the first one (devices disagree about it),
  and it can move a URB by at most a frame.
- With none, what capture delivers: both streams run on the device's one
  clock, so playback sends a frame more or less whenever capture did.
- A synchronous endpoint gets the nominal count.

In every mode the capture ring is kept on target from its own side: a
one-frame slip, spread across a URB, whenever its average fill has drifted a
quarter URB away, and a single step back when a stall has left it out of
band.

### What the log says

A stream that runs cleanly leaves one line in `TONE3000.log` (which
`./script/android-dev.sh log` follows): what was opened, with the audio
class, bus speed, rate, formats, pacing mode and buffer size. After that
the device writes only when something is wrong:

- an open that failed, with the reason and the interface's descriptors in
  hex, which is enough to reproduce it as a test fixture;
- breaks in the audio, at most one line every ten seconds: the count since
  the stream settled under the start's silence, split into DSP blocks that
  finished late and breaks on the USB side (the transfers an interface
  fails as it is unplugged are not counted);
- audio threads the system refused realtime scheduling;
- an interface that stopped responding, or that Android did not take back;
- USB Direct not reopened because the app closed while it last started.
