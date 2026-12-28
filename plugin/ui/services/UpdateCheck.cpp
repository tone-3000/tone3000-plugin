#include "UpdateCheck.h"

#include <juce_events/juce_events.h>
#include <charconv>

namespace t3k::ui {

UpdateCheck::UpdateCheck(ToneSession& session, UiPrefs& prefs, const juce::String& localVersion, bool enabled,
                         UpdateInstaller::Download download)
    : session_(session), prefs_(prefs), localVersion_(localVersion),
      enabled_(enabled && localVersion.isNotEmpty()), download_(std::move(download)) {
  if (!enabled_) return;
  refreshAccount();
  session_.addListener(this);
  prefs_.addListener(this);
  if (!automatic()) return;
  juce::MessageManager::callAsync(scope_.wrap([this] { check(false); }));
  startTimer(kRecheckMs);
}

UpdateCheck::~UpdateCheck() {
  stopTimer();
  if (enabled_) {
    prefs_.removeListener(this);
    session_.removeListener(this);
  }
  discard();
  // ThreadPool otherwise force-stops a worker after five seconds, possibly
  // inside WinTrust. The worker never waits for the message thread.
  if (worker_) worker_->removeAllJobs(true, -1);
}

int UpdateCheck::compareVersions(const juce::String& a, const juce::String& b) {
  struct Parsed {
    juce::Array<int> numbers;
    juce::StringArray stage;  // empty for a final release
  };
  const auto parse = [](const juce::String& v) {
    const auto text = v.trim().trimCharactersAtStart("vV");
    Parsed out;
    juce::StringArray segments;
    segments.addTokens(text.upToFirstOccurrenceOf("-", false, false), ".", {});
    for (const auto& s : segments) out.numbers.add(s.getIntValue());
    if (text.containsChar('-')) out.stage.addTokens(text.fromFirstOccurrenceOf("-", false, false), ".", {});
    return out;
  };
  const auto sign = [](int diff) { return diff < 0 ? -1 : diff > 0 ? 1 : 0; };
  const auto pa = parse(a), pb = parse(b);
  for (int i = 0; i < juce::jmax(pa.numbers.size(), pb.numbers.size()); ++i) {
    const int na = i < pa.numbers.size() ? pa.numbers[i] : 0, nb = i < pb.numbers.size() ? pb.numbers[i] : 0;
    if (na != nb) return na < nb ? -1 : 1;
  }
  // Same numbers: a pre-release is older than the final release.
  if (pa.stage.isEmpty() || pb.stage.isEmpty()) return (pa.stage.isEmpty() ? 1 : 0) - (pb.stage.isEmpty() ? 1 : 0);
  // Two pre-releases: stage by stage, numbers by value and below words,
  // words alphabetically, and the shorter one first when all else is equal.
  const auto numeric = [](const juce::String& s) { return s.isNotEmpty() && s.containsOnly("0123456789"); };
  for (int i = 0; i < juce::jmin(pa.stage.size(), pb.stage.size()); ++i) {
    const auto& sa = pa.stage[i];
    const auto& sb = pb.stage[i];
    const bool da = numeric(sa), db = numeric(sb);
    if (da && db) {
      if (const auto diff = sa.getLargeIntValue() - sb.getLargeIntValue(); diff != 0) return diff < 0 ? -1 : 1;
    } else if (da != db) {
      return da ? -1 : 1;
    } else if (const int diff = sign(sa.compareIgnoreCase(sb)); diff != 0) {
      return diff;
    }
  }
  return sign(pa.stage.size() - pb.stage.size());
}

std::optional<UpdateInfo> UpdateCheck::parsePayload(const juce::var& body) {
  if (!body.isObject()) return std::nullopt;
  const auto version = body["version"], message = body["message_html"], url = body["url"];
  if (!version.isString() || !message.isString() || !url.isString()) return std::nullopt;
  // Check each number against the type used by compareVersions. A malformed
  // reply must not turn into a successful "up to date" result.
  const auto fits = [](const juce::String& part, auto number) {
    const auto* start = part.toRawUTF8();
    const auto* end = start + part.getNumBytesAsUTF8();
    const auto parsed = std::from_chars(start, end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end;
  };
  auto text = version.toString().trim();
  if (text.startsWithIgnoreCase("v")) text = text.substring(1);
  const auto numbers = text.upToFirstOccurrenceOf("-", false, false);
  if (numbers.isEmpty()) return std::nullopt;
  for (const auto& part : juce::StringArray::fromTokens(numbers, ".", {}))
    if (!fits(part, int{})) return std::nullopt;
  if (text.containsChar('-')) {
    const auto stage = text.fromFirstOccurrenceOf("-", false, false);
    if (stage.isEmpty()) return std::nullopt;
    for (const auto& part : juce::StringArray::fromTokens(stage, ".", {}))
      if (part.isEmpty() || !part.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") ||
          (part.containsOnly("0123456789") && !fits(part, juce::int64{}))) return std::nullopt;
  }
  const auto link = url.toString();
  if (!link.startsWithIgnoreCase("http://") && !link.startsWithIgnoreCase("https://")) return std::nullopt;
  return UpdateInfo{version.toString(), message.toString(), link};
}

juce::int64 UpdateCheck::snoozeUntil() const {
  const auto stored = prefs_.getJson(UiPrefs::kUpdateNotice);
  const auto until = stored.isObject() ? stored["snoozeUntil"] : juce::var();
  return until.isDouble() || until.isInt() || until.isInt64() ? static_cast<juce::int64>(until) : 0;
}

bool UpdateCheck::stableVersion(const juce::String& version) {
  if (version.length() > 17 || !version.containsOnly("0123456789.")) return false;
  const auto parts = juce::StringArray::fromTokens(version, ".", {});
  if (parts.size() != 3) return false;
  for (const auto& part : parts)
    if (part.isEmpty() || part.length() > 5 || part.getIntValue() > 65535 ||
        (part.length() > 1 && part.startsWithChar('0'))) return false;
  return true;
}

bool UpdateCheck::nativeOffer() const {
  return canDownload() && update_ && stableVersion(update_->version);
}

bool UpdateCheck::autoDownload() const {
  return canDownload() && automatic() && prefs_.getBool(UiPrefs::kDownloadUpdates, false);
}

bool UpdateCheck::autoInstall() const {
  return !installRevoked_ && autoDownload() && prefs_.getBool(UiPrefs::kInstallUpdates, false);
}

void UpdateCheck::setAutomatic(bool on) {
  if (!enabled_) return;
  if (!on) setAutoDownload(false);
  prefs_.setBool(UiPrefs::kCheckUpdates, on);
}

void UpdateCheck::setAutoDownload(bool on) {
  if (!enabled_ || (on && (!canDownload() || !automatic()))) return;
  if (!on) setAutoInstall(false);
  prefs_.setBool(UiPrefs::kDownloadUpdates, on);
}

void UpdateCheck::setAutoInstall(bool on) {
  if (!enabled_ || (on && !autoDownload())) return;
  installRevoked_ = !on;
  prefs_.setBool(UiPrefs::kInstallUpdates, on);
}

void UpdateCheck::notifyStatus() {
  listeners_.call([](Listener& l) { l.updateStatusChanged(); });
}

void UpdateCheck::discard() {
  transfer_.reset();
  if (cancel_) *cancel_ = true;
  cancel_.reset();
  package_.reset();
  automaticTransfer_ = false;
  status_.clear();
}

bool UpdateCheck::refreshAccount() {
  const bool signedIn = session_.authenticated();
  const auto user = session_.user();
  const auto id = user ? user->id : juce::String();
  // Sign-in is announced before the first profile arrives. Later profile
  // refreshes are also announced, even when only the avatar changed.
  const bool sameAccount = signedIn_ && signedIn && id.isNotEmpty() && (userId_.isEmpty() || id == userId_);
  signedIn_ = signedIn;
  userId_ = id;
  return !sameAccount;
}

void UpdateCheck::sessionChanged() {
  if (!refreshAccount()) {
    prefs_.sync();
    return;
  }
  // A sign-in gated release may no longer be offered after a logout.
  scope_.reset();
  checking_ = false;
  discard();
  update_.reset();
  notice_.reset();
  listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
  check(false);
}

void UpdateCheck::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kCheckUpdates) {
    if (automatic()) {
      startTimer(kRecheckMs);
      check(false);
    } else {
      stopTimer();
      scope_.reset();
      checking_ = false;
      discard();
      notice_.reset();
      listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
    }
  } else if (key == UiPrefs::kShowUpdateNotices) {
    if (!showNotices() && notice_) {
      notice_.reset();
      listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
    }
  } else if (key == UiPrefs::kDownloadUpdates) {
    if (!autoDownload() && automaticTransfer_) discard();
    if (autoDownload()) cancelledVersion_.clear();
    if (autoDownload() && nativeOffer() && !ready() && !downloading() &&
        juce::Time::currentTimeMillis() >= snoozeUntil()) startDownload(true);
  } else if (key == UiPrefs::kUpdateNotice && juce::Time::currentTimeMillis() < snoozeUntil()) {
    discard();
    notice_.reset();
    listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
  } else if (key == UiPrefs::kInstallUpdates) {
    if (!autoInstall()) installRevoked_ = true;
  } else {
    return;
  }
  notifyStatus();
}

void UpdateCheck::checkNow() { check(true); }

void UpdateCheck::check(bool manual) {
  if (!enabled_) return;
  prefs_.sync();
  if (!manual && !automatic()) return;
  if (checking_) {
    manualCheck_ |= manual;
    return;
  }
  manualCheck_ = manual;
  scope_.reset();
  checking_ = true;
  notifyStatus();
  session_.fetchPluginVersion(scope_.wrap([this](Result<juce::var> result) {
    checking_ = false;
    const bool manual = manualCheck_;
    auto info = result ? parsePayload(*result) : std::nullopt;
    if (!info) {
      if (manual && !ready() && !downloading()) status_ = "Could not check for updates. Try again later.";
      notifyStatus();
      return;
    }
    if (compareVersions(info->version, localVersion_) <= 0) info.reset();
    if (!info || !update_ || update_->version != info->version) discard();
    const bool due = juce::Time::currentTimeMillis() >= snoozeUntil();
    const bool background = info && autoInstall() && stableVersion(info->version) &&
                            info->version != cancelledVersion_;
    auto notice = !manual && showNotices() && due && info && info->version != hiddenVersion_ && !background
                      ? info : std::nullopt;
    const bool changed = notice_ != notice || update_ != info;
    update_ = std::move(info);
    notice_ = std::move(notice);
    if (!downloading() && !ready()) {
      if (manual) status_ = update_ ? juce::String() : juce::String("You're up to date.");
      if (due && autoDownload() && nativeOffer() && update_->version != cancelledVersion_)
        startDownload(true);
    }
    if (changed) listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
    notifyStatus();
  }));
}

void UpdateCheck::startDownload(bool automaticDownload) {
  if (!nativeOffer() || downloading() || ready()) return;
  if (!worker_) worker_ = std::make_unique<juce::ThreadPool>(1);
  automaticTransfer_ = automaticDownload;
  cancel_ = std::make_shared<std::atomic<bool>>(false);
  status_ = "Downloading and verifying the Windows installer.";
  auto done = transfer_.wrap([this](std::shared_ptr<UpdateInstaller> package) {
    cancel_.reset();
    package_ = std::move(package);
    if (ready()) {
      status_.clear();
    } else {
      status_ = "Could not download or verify the installer. Retry or open the download page in Settings.";
      cancelledVersion_ = update_->version;
      if (automaticTransfer_ && autoInstall() && showNotices() && hiddenVersion_ != update_->version && !notice_) {
        notice_ = update_;
        listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
      }
    }
    notifyStatus();
  });
  worker_->addJob([download = download_, version = update_->version, cancel = cancel_, done] {
    if (*cancel) return;
    auto package = download(version, *cancel);
    if (!*cancel) juce::MessageManager::callAsync([done, package] { done(package); });
  });
  notifyStatus();
}

juce::String UpdateCheck::status() const {
  if (!ready()) return status_;
  return autoInstall() && automaticTransfer_
             ? "Verified. Setup will start when you quit. Close your DAW first."
             : "Verified. Save your work and close your DAW before installing.";
}

juce::String UpdateCheck::actionLabel() const {
  if (downloading()) return "Cancel download";
  return "Download update";
}

void UpdateCheck::downloadOrCancel() {
  if (!update_ || ready()) return;
  if (!nativeOffer()) {
    juce::URL(update_->url).launchInDefaultBrowser();
  } else if (downloading()) {
    cancelledVersion_ = update_->version;
    discard();
    status_ = "Download cancelled.";
    notifyStatus();
  } else {
    startDownload(false);
  }
}

void UpdateCheck::install() {
  // A press that began on Cancel must never quit the application, even
  // when verification completes between mouse-down and mouse-up.
  if (!ready()) return;
  const auto package = std::move(package_);
  discard();
  if (package->launch(false)) {
    if (quitAfterLaunch) quitAfterLaunch();
  } else {
    if (update_) cancelledVersion_ = update_->version;
    status_ = "Setup did not start. You can try again.";
    notifyStatus();
  }
}

std::unique_ptr<UpdateCheck::ExitTask> UpdateCheck::prepareToQuit() {
  if (!worker_) return {};
  auto task = std::make_unique<ExitTask>();
  // Check before reloading as well. If a preference write failed, the
  // stale value on disk cannot restore consent withdrawn in this editor.
  const auto eligible = [&] { return ready() && automaticTransfer_ && autoInstall(); };
  if (eligible() && prefs_.sync() && eligible() && juce::Time::currentTimeMillis() >= snoozeUntil())
    task->package = std::move(package_);
  discard();
  task->worker = std::move(worker_);
  return task;
}

UpdateCheck::ExitTask::~ExitTask() {
  if (worker) worker->removeAllJobs(true, -1);
  worker.reset();
  if (package) package->launch(true);
}

void UpdateCheck::continuePlaying() {
  if (!notice_) return;
  hiddenVersion_ = notice_->version;
  notice_.reset();
  listeners_.call([](Listener& l) { l.updateNoticeChanged(); });
}

void UpdateCheck::remindLater(int days) {
  auto* obj = new juce::DynamicObject();
  obj->setProperty("snoozeUntil", juce::Time::currentTimeMillis() + days * 24LL * 60 * 60 * 1000);
  prefs_.setJson(UiPrefs::kUpdateNotice, juce::var(obj));
}

}  // namespace t3k::ui
