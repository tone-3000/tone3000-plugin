#pragma once

#include <juce_core/juce_core.h>
#if !JUCE_WINDOWS
 #include <fcntl.h>
 #include <sys/file.h>
 #include <unistd.h>
#endif

namespace t3k {

// Fail fast instead of waiting on the editor thread. On Unix, JUCE's
// process-scoped lock can be re-entered by another plugin format in the
// same DAW (and is a stub on iOS). flock belongs to this open descriptor.
class PresetWriteLock {
public:
#if JUCE_WINDOWS
  explicit PresetWriteLock(const juce::File& dir)
      : process("TONE3000.presets." + juce::String::toHexString(dir.getFullPathName().hashCode64())),
        held(process.enter(0)) {}

  ~PresetWriteLock() { if (held) process.exit(); }
#else
  explicit PresetWriteLock(const juce::File& dir) {
    if (!dir.isDirectory() && dir.createDirectory().failed()) return;
    fd = ::open(dir.getFullPathName().toRawUTF8(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    held = fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0;
  }

  ~PresetWriteLock() { if (fd >= 0) ::close(fd); }
#endif
  explicit operator bool() const { return held; }

private:
#if JUCE_WINDOWS
  juce::InterProcessLock process;
#else
  int fd = -1;
#endif
  bool held = false;
  JUCE_DECLARE_NON_COPYABLE(PresetWriteLock)
};

}  // namespace t3k
