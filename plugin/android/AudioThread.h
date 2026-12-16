// Scheduling for threads that run audio on Android.
//
// Android gives realtime priority (SCHED_FIFO) only to the callback threads
// the audio service creates for AAudio streams. Any other app thread runs
// under the normal scheduler, where even nice -19 can wait milliseconds to
// run. What a thread on a millisecond deadline gets here:
//
// - RealtimeThread: a thread borrowed from an AAudio stream's callback: a
//   shared, silent output stream whose first callback runs the body and
//   never returns until the body does. The audio service made that thread
//   SCHED_FIFO. Each one costs an audio-service round trip to start.
// - promoteCurrentThread(): for any other thread, SCHED_FIFO where the
//   device allows it, otherwise nice -19 (THREAD_PRIORITY_URGENT_AUDIO).
// - keepOnPerformanceCores(): keeps a DSP thread off the efficiency cores
//   of a big.LITTLE CPU, where the same block takes two to three times as
//   long and a parallel section waits for its slowest thread.
// - PerformanceHint: an Android Dynamic Performance Framework session
//   (API 33+). Told the deadline and how long each cycle actually took, the
//   kernel keeps the thread on a core and at a clock that meets it, instead
//   of letting a light load ramp the CPU down until a heavier block misses.
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace t3k::android {

enum class AudioPriority { fifo, urgentNice, unchanged, pending };

/** Raise the calling thread to audio priority and name it (at most 15
    characters show in systrace and ps). A thread already realtime keeps
    its scheduling. */
AudioPriority promoteCurrentThread(const char* name);

/** The performance cores: those with at least half the largest core's
    capacity (all of them on a CPU whose cores are alike), and at least two
    wherever the CPU has two. */
int performanceCoreCount();

/** Confine the calling thread to the performance cores. Android puts a
    thread back on every core whenever the app changes scheduling group (to
    the background and back), so a DSP thread calls this every cycle: it is
    one system call while nothing has changed, and none on a CPU whose cores
    are alike. */
void keepOnPerformanceCores();

/** I/O threads keep the priority the audio service gives its callbacks; DSP
    threads take the step below, so a long DSP block never holds up I/O. */
enum class ThreadRole { io, dsp };

/** Runs body on a SCHED_FIFO thread borrowed from AAudio, or, where no
    stream opens, on a promoted normal thread. The body returns when its
    owner tells it to; the destructor waits for that.

    The borrowed stream plays silence to outputDeviceId. Only a fast
    track's callback is realtime, and an output has few of them, so the
    stream goes to an output nothing else here is using. With no such
    output (id 0) no stream is opened: the system's default route may be
    the very device the caller has taken over. */
class RealtimeThread {
 public:
  RealtimeThread(const char* name, ThreadRole role, int32_t outputDeviceId,
                 std::function<void()> body);
  ~RealtimeThread();
  RealtimeThread(const RealtimeThread&) = delete;
  RealtimeThread& operator=(const RealtimeThread&) = delete;

  /** The scheduling the thread got; pending until it has started. */
  AudioPriority priority() const;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

/** An ADPF session over a set of threads. Inactive (every call a no-op) below
    API 33 or when the device offers no hint manager. Not thread-safe: one
    thread reports. */
class PerformanceHint {
 public:
  PerformanceHint() = default;
  PerformanceHint(const std::vector<pid_t>& threads, int64_t targetNs);
  ~PerformanceHint();
  PerformanceHint(const PerformanceHint&) = delete;
  PerformanceHint& operator=(const PerformanceHint&) = delete;

  void reportActual(int64_t actualNs);

 private:
  void* session_ = nullptr;
};

}  // namespace t3k::android
