// Update check (useUpdateNotice.ts). Pings the version endpoint when the
// editor opens, every hour after that while it stays open, and whenever the
// session appears or disappears (a just-signed-in beta tester gets their
// payload; logout drops a beta-only notice), surfacing an "update available"
// notice when the published version is newer than the running build.
// Deliberately best-effort:
//
// - Off entirely unless the build sets T3K_UPDATE_NOTICE (forks skip it).
// - Never blocks: the reply lands whenever the session gets it.
// - Background failures are quiet. A manual check reports errors in Settings.
//
// Dismissing the notice snoozes it for 1, 7 or 30 days (per machine). The
// endpoint is still polled on the same cadence while checks are enabled.
// A reminder also defers automatic download and installation. "Don't show
// again" only hides notices. The update stays available in Settings.
#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <optional>

#include "ToneSession.h"
#include "UiPrefs.h"
#include "UpdateInstaller.h"
#include "core/AsyncScope.h"

namespace t3k::ui {

struct UpdateInfo {
  juce::String version;
  juce::String messageHtml;
  juce::String url;

  bool operator==(const UpdateInfo& o) const {
    return version == o.version && messageHtml == o.messageHtml && url == o.url;
  }
  bool operator!=(const UpdateInfo& o) const { return !(*this == o); }
};

class UpdateCheck : private ToneSession::Listener, private UiPrefs::Listener, private juce::Timer {
public:
  // Re-check cadence while the editor stays open.
  static constexpr int kRecheckMs = 60 * 60 * 1000;

  struct Listener {
    virtual ~Listener() = default;
    virtual void updateNoticeChanged() = 0;
    virtual void updateStatusChanged() {}
  };

  UpdateCheck(ToneSession& session, UiPrefs& prefs, const juce::String& localVersion, bool enabled,
              UpdateInstaller::Download download = {});
  ~UpdateCheck() override;

  // The update to show in the startup modal; empty once snoozed.
  const std::optional<UpdateInfo>& notice() const { return notice_; }
  // The available update regardless of snooze, for Settings.
  const std::optional<UpdateInfo>& update() const { return update_; }
  const juce::String& localVersion() const { return localVersion_; }

  void remindLater(int days);
  void continuePlaying();
  bool available() const { return enabled_; }
  bool automatic() const { return enabled_ && prefs_.getBool(UiPrefs::kCheckUpdates, true); }
  bool showNotices() const { return enabled_ && prefs_.getBool(UiPrefs::kShowUpdateNotices, true); }
  void setShowNotices(bool on) { if (enabled_) prefs_.setBool(UiPrefs::kShowUpdateNotices, on); }
  bool canDownload() const { return enabled_ && download_ != nullptr; }
  bool autoDownload() const;
  bool autoInstall() const;
  void setAutomatic(bool on);
  void setAutoDownload(bool on);
  void setAutoInstall(bool on);
  void checkNow();
  bool checking() const { return checking_; }
  bool downloading() const { return cancel_ != nullptr; }
  bool ready() const { return package_ != nullptr; }
  bool nativeOffer() const;
  juce::String status() const;
  juce::String actionLabel() const;
  void downloadOrCancel();
  void install();

  // JUCE deletes this after the standalone holder and its settings have
  // shut down. Tests can also own and finish it explicitly.
  struct ExitTask final : juce::DeletedAtShutdown {
    ~ExitTask() override;
    std::unique_ptr<juce::ThreadPool> worker;
    std::shared_ptr<UpdateInstaller> package;
  };
  std::unique_ptr<ExitTask> prepareToQuit();
  std::function<void()> quitAfterLaunch;

  // Only public, stable, canonical x.y.z releases have installer support.
  static bool stableVersion(const juce::String& version);

  void addListener(Listener* l) { listeners_.add(l); }
  void removeListener(Listener* l) { listeners_.remove(l); }

  // Dot-separated numeric versions with an optional pre-release stage after
  // a hyphen ("1.2.3", "1.2.3-beta", "1.2.3-beta.2"; a leading "v" tolerated).
  // A pre-release is older than the final release of the same numbers, and
  // stages order as beta < beta.2 < rc. Positive when a > b: a strictly-newer
  // check, so dev builds and forks ahead of the public release are never
  // prompted, and a beta is prompted once its final release is out.
  static int compareVersions(const juce::String& a, const juce::String& b);
  // The remote payload is untrusted input: exact shape and an http(s) url.
  static std::optional<UpdateInfo> parsePayload(const juce::var& body);

private:
  void sessionChanged() override;
  bool refreshAccount();
  void prefChanged(const juce::String& key) override;
  void timerCallback() override { check(false); }
  void check(bool manual);
  void discard();
  void startDownload(bool automatic);
  void notifyStatus();
  juce::int64 snoozeUntil() const;

  ToneSession& session_;
  UiPrefs& prefs_;
  juce::String localVersion_;
  bool enabled_;
  bool signedIn_ = false;
  juce::String userId_;
  bool checking_ = false, manualCheck_ = false, automaticTransfer_ = false, installRevoked_ = false;
  juce::String status_, hiddenVersion_, cancelledVersion_;
  UpdateInstaller::Download download_;
  std::unique_ptr<juce::ThreadPool> worker_;
  std::shared_ptr<std::atomic<bool>> cancel_;
  std::shared_ptr<UpdateInstaller> package_;
  std::optional<UpdateInfo> notice_, update_;
  AsyncScope scope_, transfer_;
  juce::ListenerList<Listener> listeners_;
};

}  // namespace t3k::ui
