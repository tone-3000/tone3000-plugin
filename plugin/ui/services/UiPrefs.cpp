#include "UiPrefs.h"
#include "../../include/StoreLock.h"

#include <optional>

namespace t3k::ui {

// The editor and transfer worker keep separate copies. Serialize their
// read-modify-write transactions without blocking ordinary UI reads.
namespace {
juce::CriticalSection transactions;
}

// Keep JUCE's lock for compatibility with older hosts. On Unix, also
// serialize plugin formats in the same process and iOS app extensions.
// Release before notifying listeners, which may themselves edit preferences.
class UiPrefs::Guard {
public:
  explicit Guard(const UiPrefs& prefs) : lock_(prefs.lock_) {
    if (!lock_) return;
#if !JUCE_WINDOWS
    const auto folder = prefs.file_->getFile().getParentDirectory();
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + kLockTimeoutMs;
    while (!folderLock_.emplace(folder)) {
      if (juce::Time::getMillisecondCounterHiRes() >= deadline) return;
      juce::Thread::sleep(5);
    }
#endif
    held_ = lock_->enter(kLockTimeoutMs);
  }
  ~Guard() { release(); }
  void release() {
    if (held_) lock_->exit();
    held_ = false;
    folderLock_.reset();
  }
  bool available() const { return lock_ == nullptr || held_; }
private:
  const juce::ScopedLock local_{transactions};
  std::optional<StoreLock> folderLock_;
  juce::InterProcessLock* lock_;
  bool held_ = false;
};

UiPrefs::UiPrefs(juce::PropertiesFile* file, juce::InterProcessLock* lock) : file_(file), lock_(lock) {}

UiPrefs::~UiPrefs() {
  if (file_ != nullptr) file_->saveIfNeeded();
}

juce::String UiPrefs::get(const juce::String& key, const juce::String& fallback) const {
  if (file_ != nullptr)
    return file_->containsKey(key) ? file_->getValue(key) : fallback;
  auto it = memory_.find(key);
  return it == memory_.end() ? fallback : it->second;
}

bool UiPrefs::getBool(const juce::String& key, bool fallback) const {
  const auto v = get(key);
  if (v == "true") return true;
  if (v == "false") return false;
  return fallback;
}

juce::var UiPrefs::getJson(const juce::String& key) const {
  const auto raw = get(key);
  return raw.isEmpty() ? juce::var() : juce::JSON::parse(raw);
}

void UiPrefs::set(const juce::String& key, const juce::String& value) {
  if (file_ == nullptr) {
    if (auto it = memory_.find(key); it != memory_.end() && it->second == value) return;
    memory_[key] = value;
    notify({key});
    return;
  }
  Guard guard(*this);
  if (!guard.available()) return;
  auto changed = pullLocked();
  if (!file_->containsKey(key) || file_->getValue(key) != value) {
    file_->setValue(key, value);
    file_->save();
    changed.addIfNotAlreadyThere(key);
  }
  guard.release();
  notify(changed);
}

void UiPrefs::setJson(const juce::String& key, const juce::var& value) {
  set(key, juce::JSON::toString(value, true));
}

bool UiPrefs::replaceIfCurrent(const juce::String& key, const juce::String& expected, const juce::String& next) {
  if (file_ == nullptr) {
    if (get(key) != expected) return false;
    set(key, next);
    return true;
  }
  Guard guard(*this);
  if (!guard.available()) return false;
  bool readFailed = false;
  auto changed = pullLocked(&readFailed);
  if (readFailed || get(key) != expected) {
    guard.release();
    notify(changed);
    return false;
  }
  const bool existed = file_->containsKey(key);
  file_->setValue(key, next);
  const bool saved = file_->save();
  if (saved) {
    changed.addIfNotAlreadyThere(key);
  } else {
    if (existed) file_->setValue(key, expected);
    else file_->removeValue(key);
    file_->setNeedsToBeSaved(false);
  }
  guard.release();
  notify(changed);
  return saved;
}

void UiPrefs::remove(const juce::String& key) {
  if (file_ == nullptr) {
    if (memory_.erase(key) == 0) return;
    notify({key});
    return;
  }
  Guard guard(*this);
  if (!guard.available()) return;
  auto changed = pullLocked();
  if (file_->containsKey(key)) {
    file_->removeValue(key);
    file_->save();
    changed.addIfNotAlreadyThere(key);
  }
  guard.release();
  notify(changed);
}

// Transfers run on a worker. Serialize the entire reload with editor writes
// in this process as well as other hosts. A failed read is not an empty set.
bool UiPrefs::readCurrent(const juce::String& key, juce::String& value) {
  if (file_ == nullptr) {
    value = get(key);
    return true;
  }
  Guard guard(*this);
  if (!guard.available()) return false;
  bool failed = false;
  const auto changed = pullLocked(&failed);
  if (!failed) value = get(key);
  guard.release();
  notify(changed);
  return !failed;
}

void UiPrefs::sync() {
  if (file_ == nullptr) return;
  Guard guard(*this);
  if (!guard.available()) return;
  const auto changed = pullLocked();
  guard.release();
  notify(changed);
}

juce::StringArray UiPrefs::pullLocked(bool* readFailed) {
  // Nothing on disk yet (first run): ours is the only copy.
  if (!file_->getFile().existsAsFile()) {
    if (readFailed && file_->getAllProperties().size() != 0) *readFailed = true;
    return {};
  }
  const juce::StringPairArray before = file_->getAllProperties();
  file_->clear();
  if (!file_->reload()) {  // unreadable: keep what we had
    if (readFailed != nullptr) *readFailed = true;
    for (const auto& k : before.getAllKeys()) file_->setValue(k, before[k]);
    file_->setNeedsToBeSaved(false);
    return {};
  }
  file_->setNeedsToBeSaved(false);  // clear() + reload() only marked it dirty
  const auto& after = file_->getAllProperties();
  juce::StringArray changed;
  for (const auto& k : before.getAllKeys())
    if (!after.containsKey(k) || after[k] != before[k]) changed.add(k);
  for (const auto& k : after.getAllKeys())
    if (!before.containsKey(k)) changed.add(k);
  return changed;
}

void UiPrefs::notify(const juce::StringArray& keys) {
  for (const auto& key : keys) listeners.call([&](Listener& l) { l.prefChanged(key); });
}

}  // namespace t3k::ui
