#!/usr/bin/env bash
# Android build / install / run / log loop over adb. During audio work adb
# runs over Wi-Fi (the tablet's USB-C port carries the interface); any adb
# transport works.
#
#   ./script/android-dev.sh build      # debug APK (arm64-v8a)
#   ./script/android-dev.sh release    # release APK
#   ./script/android-dev.sh install    # adb install -r the debug APK
#   ./script/android-dev.sh run        # (re)start the app
#   ./script/android-dev.sh log        # follow the app's own log (debug builds)
#   ./script/android-dev.sh logcat     # follow logcat for the app's process
#   ./script/android-dev.sh pair <ip:port> <code>   # wireless debugging
#   ./script/android-dev.sh connect <ip:port>
#
# JAVA_HOME and ANDROID_HOME are used when set; otherwise Android Studio's
# bundled JDK and the SDK where Android Studio installs it.
set -euo pipefail
cd "$(dirname "$0")/.."

case "$(uname -s)" in
  Darwin)
    _studio_jdk="/Applications/Android Studio.app/Contents/jbr/Contents/Home"
    _sdk="$HOME/Library/Android/sdk"
    ;;
  *)
    _studio_jdk="/opt/android-studio/jbr"
    _sdk="$HOME/Android/Sdk"
    ;;
esac
if [ -z "${JAVA_HOME:-}" ] && [ -d "$_studio_jdk" ]; then
  export JAVA_HOME="$_studio_jdk"
fi
export ANDROID_HOME="${ANDROID_HOME:-$_sdk}"
export PATH="$ANDROID_HOME/platform-tools:$PATH"

PKG=com.TONE3000.TONE3000
APK=android/app/build/outputs/apk/debug/app-debug.apk
LOG=files/TONE3000/TONE3000.log

MODE=${1:-}
[ -n "$MODE" ] || { sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
shift

case "$MODE" in
  build)   (cd android && ./gradlew assembleDebug) ;;
  release) (cd android && ./gradlew assembleRelease) ;;
  install) adb install -r -t "$APK" ;;
  run)
    adb shell am force-stop "$PKG"
    adb shell am start -n "$PKG/.MainActivity"
    ;;
  log)     adb shell run-as "$PKG" tail -f "$LOG" ;;
  logcat)  adb logcat --pid="$(adb shell pidof "$PKG")" ;;
  pair|connect) adb "$MODE" "$@" ;;
  *)
    echo "unknown mode: $MODE" >&2
    exit 1
    ;;
esac
