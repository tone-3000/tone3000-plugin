#pragma once

#include <juce_core/juce_core.h>
#include <atomic>

namespace t3k {

// Serialize the short install/rollback window with ordinary preset edits.
// InterProcessLock alone can re-enter within one process. Never wait for
// another host or a transfer on the editor thread.
class PresetWriteLock {
public:
  explicit PresetWriteLock(const juce::File& dir)
      : process("TONE3000.presets." + juce::String::toHexString(dir.getFullPathName().hashCode64())) {
    if (busy.test_and_set()) return;
    if (!(held = process.enter(0))) busy.clear();
  }

  ~PresetWriteLock() {
    if (held) {
      process.exit();
      busy.clear();
    }
  }

  explicit operator bool() const { return held; }

private:
  inline static std::atomic_flag busy{};
  juce::InterProcessLock process;
  bool held = false;
  JUCE_DECLARE_NON_COPYABLE(PresetWriteLock)
};

}  // namespace t3k
