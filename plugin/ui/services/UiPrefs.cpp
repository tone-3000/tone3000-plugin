#include "UiPrefs.h"
#include "../../include/StoreLock.h"

#include <optional>

namespace t3k::ui {

// The editor and transfer worker keep separate copies. Serialize their
// read-modify-write transactions without blocking ordinary UI reads.
namespace {
juce::CriticalSection transactions;

// Only recover a readable, broken XML preferences file. A lock or I/O
// failure must leave the live file alone. Keep the original for recovery.
bool preserveBrokenPreferences(const juce::File& file) {
  if (!file.existsAsFile() || file.isSymbolicLink() || !file.hasWriteAccess()) return false;
  juce::MemoryBlock bytes;
  {
    juce::FileInputStream input(file);
    if (!input.openedOk()) return false;
    const auto size = input.getTotalLength();
    input.readIntoMemoryBlock(bytes);
    if (input.getStatus().failed() || size != static_cast<juce::int64>(bytes.getSize())) return false;
  }
  if (bytes.getSize() != 0) {
    const auto text = bytes.toString().trimStart();
    if (!text.startsWithChar('<') || juce::parseXML(text)) return false;
  }
  return file.moveFileTo(file.getSiblingFile(file.getFileName() + ".invalid").getNonexistentSibling());
}
}

// Keep JUCE's lock for compatibility with older hosts. On Unix, also
// serialize plugin formats in the same process and iOS app extensions.
// End each transaction before notifying listeners, which may edit preferences.
class UiPrefs::Guard {
public:
  explicit Guard(const UiPrefs& prefs) : lock_(prefs.lock_) {
    if (!lock_) return;
#if !JUCE_WINDOWS
    const auto folder = prefs.file_->getFile().getParentDirectory();
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + kLockTimeoutMs;
    while (!folderLock_.emplace(folder)) {
      if (!folderLock_->retryable() || juce::Time::getMillisecondCounterHiRes() >= deadline) return;
      juce::Thread::sleep(5);
    }
#endif
    held_ = lock_->enter(kLockTimeoutMs);
  }
  ~Guard() {
    if (held_) lock_->exit();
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

bool UiPrefs::set(const juce::String& key, const juce::String& value) {
  const bool saved = write(key, &value);
  if (!saved && onWriteFailed) onWriteFailed();
  return saved;
}

bool UiPrefs::setJson(const juce::String& key, const juce::var& value) {
  return set(key, juce::JSON::toString(value, true));
}

void UiPrefs::remove(const juce::String& key) {
  if (!write(key, nullptr) && onWriteFailed) onWriteFailed();
}

bool UiPrefs::replaceIfCurrent(const juce::String& key, const juce::String& expected, const juce::String& next) {
  return write(key, &next, &expected);
}

// A null value removes the key. Roll back failed writes even for ordinary
// toggles. A dirty PropertiesFile otherwise retries the entire stale snapshot
// on destruction, overwriting any setlists another instance just imported.
bool UiPrefs::write(const juce::String& key, const juce::String* value, const juce::String* expected) {
  if (file_ == nullptr) {
    if (expected && get(key) != *expected) return false;
    if (value) {
      if (auto it = memory_.find(key); it != memory_.end() && it->second == *value) return true;
      memory_[key] = *value;
    } else if (memory_.erase(key) == 0) {
      return true;
    }
    notify({key});
    return true;
  }
  juce::StringArray changed;
  bool saved = false;
  {
    Guard guard(*this);
    if (!guard.available()) return false;
    bool failed = false;
    // A user reset the file while the editor was open. An ordinary edit can
    // start a fresh file, but must not resurrect stale sign-ins or setlists.
    // A transfer still needs the exact snapshot it started with.
    if (file_->getFile().exists() || expected) changed = pullLocked(&failed);
    if (!expected && (!file_->getFile().exists() ||
                      (failed && value && preserveBrokenPreferences(file_->getFile())))) {
      failed = false;
      changed = file_->getAllProperties().getAllKeys();
      file_->clear();
      file_->setNeedsToBeSaved(false);
    }
    const bool existed = file_->containsKey(key);
    const auto previous = get(key);
    if (!failed && (!expected || previous == *expected)) {
      if (value ? (existed && previous == *value) : !existed) {
        saved = true;
      } else {
        if (value) file_->setValue(key, *value);
        else file_->removeValue(key);
        saved = file_->save();
        if (saved) {
          changed.addIfNotAlreadyThere(key);
        } else {
          if (existed) file_->setValue(key, previous);
          else file_->removeValue(key);
          file_->setNeedsToBeSaved(false);
        }
      }
    }
  }
  notify(changed);
  return saved;
}

bool UiPrefs::readCurrent(const juce::String& key, juce::String& value) {
  if (file_ == nullptr) {
    value = get(key);
    return true;
  }
  bool failed = false;
  juce::StringArray changed;
  {
    Guard guard(*this);
    if (!guard.available()) return false;
    changed = pullLocked(&failed);
    if (!failed) value = get(key);
  }
  notify(changed);
  return !failed;
}

void UiPrefs::sync() {
  if (!file_) return;
  juce::StringArray changed;
  {
    Guard guard(*this);
    if (!guard.available()) return;
    changed = pullLocked();
  }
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
