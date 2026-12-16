# Updating TONE3000

### Choose when to update

Open **Plugin Settings** and scroll to the version at the bottom. If you see
only a version number, this build has the update service disabled.

| Control | Default | What happens |
| --- | --- | --- |
| Check for Updates | On | Check when the editor opens, hourly while open and when the session changes. Turn this off to use **Check now** only. |
| Show Update Notices | On | Show a pop-up for new releases. Switch it off to see updates and errors only in Settings. |
| Download Automatically | Off | Fetch the installer in the background when a newer stable release is offered. Available in Windows x64 standalone with automatic checks on. |
| Install on Quit | Off | Start the verified automatic download's setup on normal app exit. Available with automatic downloads on. Windows may still ask for administrator approval. |

**For a quiet session**, choose **Don't show again** in the notice. This hides
pop-ups for this and future versions, including automatic download errors.
It leaves your check, download and install choices alone. To bring pop-ups
back at the next scheduled check, turn on **Check for Updates** and
**Show Update Notices** in Plugin Settings.

Turning off automatic checks also turns off automatic download and installation.
Turning off automatic download turns off installation. The app remembers your
notice preference separately. These choices stay on this machine, outside
presets and DAW projects.

**To update once on Windows x64**, open the standalone app, choose **Check now**
and then **Download update**. You can **Cancel download** or **Continue playing**
and return to Settings. Once the download is verified, save your work, close
your DAW and choose **Install and quit**. This starts the regular Windows setup
wizard. If setup cannot launch, TONE3000 stays open. Windows may ask for
administrator approval after the app has quit. If you decline, reopen the app
and try again when you're ready.

**For hands-off updates**, enable both download and installation. Finish playing
and quit normally when convenient. Setup uses the [existing Windows installer](../../script/installer/windows/tone3000.iss),
which can update the app, plug-ins and factory presets. Close your DAW before
quitting TONE3000. Setup shows progress, requests normal Windows elevation
and has instructions to avoid closing other apps, relaunching them or rebooting.
Only a fully verified automatic download is eligible. TONE3000 rechecks
your preferences at quit. Missing or unreadable preferences cancel automatic
setup. A manual download always waits for you to start it.

**To defer**, choose a reminder for 1, 7 or 30 days. Close or Escape chooses
one day. This cancels pending setup and defers automatic downloads as well as
the notice. A manual update remains available from Settings. Closing the app
before a download completes cancels it. Downloads do not resume across launches.

### Other formats and troubleshooting

Hosted plug-ins never run setup or quit a host. They keep the existing website
link, as do macOS, Linux, iOS and pre-release offers. On Windows, **Open download
page** in Settings remains available if a release has no compatible installer,
verification fails or your network restricts GitHub. Try again on a trusted
connection. An unavailable version service cannot confirm that you are up to date.

### Release and privacy contract

- Configure with `T3K_UPDATE_NOTICE=true` to enable the service. It defaults
  to off in source builds. The existing TONE3000 version request includes
  platform, local version, available device ID and optional authentication.
  Disabling checks stops scheduled version requests. Other services such as
  sign-in and the tone browser have their own network activity.
- The [version endpoint](../ui/services/Tone3000Client.cpp) chooses the
  offered version. Only a strictly newer, canonical `x.y.z` can select an
  installer. The notice URL is for the browser only.
- The [Windows downloader](../ui/services/UpdateInstaller.cpp) makes separate
  HTTPS requests without TONE3000 credentials to the public
  [GitHub releases](https://github.com/tone-3000/tone3000-plugin/releases).
  It requires the exact published stable tag and matching
  `TONE3000-vX.Y.Z-windows-x64.exe` asset. It accepts one redirect to
  `release-assets.githubusercontent.com`.
- The worker checks size (up to 256 MiB), GitHub SHA-256, Windows Authenticode
  trust with revocation checking, the validated US publisher **HOT, INC.** and
  the executable file version. A publisher or asset naming change requires a
  reviewed update here. File and directory handles remain open through launch.
  Unlaunched packages are temporary and discarded on cancellation or exit.
  Once launched, the installer is left in the Windows temporary directory.
- Installation uses [Inno Setup switches](https://jrsoftware.org/ishelp/topic_setupcmdline.htm).
  At normal shutdown JUCE saves the session and closes the audio device
  before the worker finishes and any queued setup starts. A pending
  network or Windows signature check can delay process exit. An accepted
  launch is separate from completion. Reopen TONE3000 and check the
  installed version after setup.

### Reproduce the checks

1. Run `UiTestbed --selftest`. The update tests use local responses and a
   test launcher. Run `UiTestbed --capture screenshots settings-updates load-update`
   for the settings and notice fixtures. The Windows fixture cannot run setup.
2. On Windows x64 with network access, run `UiTestbed --verify-update 0.0.14`
   to fetch and verify that public release with the production downloader.
   This command never starts setup. A pre-release such as `0.0.14-beta` must fail.
3. Before release, use a disposable Windows installation with an older
   official build and this change. Check manual setup, declining elevation,
   normal exit with a verified automatic download, and exit during a download.
   Check for files in use with a slow audio device and when already elevated.
   Confirm previous component selections, user presets and device settings
   after reopening. Closing a plug-in editor must never start setup.
