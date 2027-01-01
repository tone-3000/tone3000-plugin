#pragma once

/**
 * iOS and Android: persist the standalone app's plugin state when the app
 * leaves the foreground.
 *
 * JUCE's StandalonePluginHolder saves state through savePluginState(), which
 * has exactly two callers: StandaloneFilterWindow::closeButtonPressed() (a
 * desktop window close) and StandaloneFilterApp::systemRequestedQuit(). On a
 * phone or tablet neither ever runs: there is no close button, and
 * systemRequestedQuit() is raised only from the macOS and Windows message
 * loops. Both systems route the end of the app to appWillTerminateByForce(),
 * which tears the app down without saving, and a swipe out of the app
 * switcher delivers no termination callback at all.
 *
 * Left to JUCE, the standalone app there never writes "filterState": the
 * signal chain lives in RAM only and is gone on the next launch, while
 * user presets (their own files) and the login session (its own
 * preferences file) survive, which is what makes the loss look selective.
 *
 * reloadPluginState() is already called from StandalonePluginHolder::init(),
 * so restoring needs nothing new, only a trigger for the save. Leaving the
 * foreground is that trigger: both systems take an app out of the foreground
 * before they end it, so saving there covers a swipe out of the app switcher
 * and an eviction alike. On iOS that is the did-enter-background
 * notification (StandaloneStateAutosave.mm), on Android the activity pausing
 * (android/StandaloneStateAutosave.cpp).
 */
namespace StandaloneStateAutosave {

/** Registers the observer. Idempotent, and a no-op on desktop or outside the
    standalone app. */
void install();

}  // namespace StandaloneStateAutosave
