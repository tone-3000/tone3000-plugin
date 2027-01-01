#pragma once
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#if JUCE_MAC
#include <dispatch/dispatch.h>
#else
#include <semaphore>
#endif
#if JUCE_ANDROID
#include "android/AudioThread.h"
#endif

// A long IR's tail, convolved on its own thread and mixed back kIrTailSplit samples late.
// The audio thread finishes whatever the thread has not, so the output never depends on timing.
constexpr int kIrTailSplit = 1024;
constexpr int kIrTailChunk = 128;

// std::counting_semaphore needs macOS 11; the build targets 10.15.
#if JUCE_MAC
struct IrTailWake {
  dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
  ~IrTailWake() { dispatch_release(semaphore); }
  void post() noexcept { dispatch_semaphore_signal(semaphore); }
  void wait() noexcept { dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER); }
};
#else
struct IrTailWake {
  std::counting_semaphore<> semaphore{0};
  void post() noexcept { semaphore.release(); }
  void wait() noexcept { semaphore.acquire(); }
};
#endif

class IrTail : private juce::Thread {
public:
  static constexpr int kRing = 16384;
  static constexpr int kMaxThreadedBlock = kIrTailSplit / 2;

  explicit IrTail(std::unique_ptr<juce::dsp::Convolution> tailConvolver)
      : juce::Thread("TONE3000 IR Tail"), convolver(std::move(tailConvolver)) {
    output.clear();
#if JUCE_ANDROID
    // A realtime thread on Android is borrowed from an AAudio stream at the
    // same priority as the audio thread, where a long FFT would hold the
    // audio thread up. The tail is background work the audio thread can
    // finish itself, so it runs just below it (run(), promoteCurrentThread).
    startThread(Priority::highest);
#else
    if (!startRealtimeThread(RealtimeOptions{}.withPriority(5).withMaximumProcessingTimeMs(10.0)))
      startThread(Priority::high);
#endif
  }

  ~IrTail() override {
    signalThreadShouldExit();
    wake.post();
    stopThread(2000);
  }

  void reset() {
    claim(true);
    convolver->reset();
    output.clear();
    written.store(0, std::memory_order_relaxed);
    mixed.store(0, std::memory_order_relaxed);
    consumed = 0;
    ready.store(kIrTailSplit, std::memory_order_relaxed);
    release();
  }

  void push(const juce::dsp::AudioBlock<float>& block, bool threaded) noexcept {
    threadedTail.store(threaded, std::memory_order_relaxed);
    const int n = static_cast<int>(block.getNumSamples());
    const juce::int64 w = written.load(std::memory_order_relaxed);
    channels.store(static_cast<int>(block.getNumChannels()), std::memory_order_relaxed);
    for (size_t ch = 0; ch < block.getNumChannels(); ++ch)
      forRing(w, n, [&](int at, int off, int count) {
        juce::FloatVectorOperations::copy(input.getWritePointer(int(ch), at),
                                          block.getChannelPointer(ch) + off, count);
      });
    written.store(w + n);
    if (threaded && w % kIrTailChunk + n >= kIrTailChunk && sleeping.exchange(false))
      wake.post();
  }

  // Call after push() with the same block.
  void addTo(const juce::dsp::AudioBlock<float>& block) noexcept {
    const int n = static_cast<int>(block.getNumSamples());
    const juce::int64 r = mixed.load(std::memory_order_relaxed);
    // The thread is behind: finish here, after any chunk it has in flight.
    if (ready.load(std::memory_order_acquire) < r + n) {
      claim(true);
      while (processChunk()) {
      }
      release();
    }
    for (size_t ch = 0; ch < block.getNumChannels(); ++ch)
      forRing(r, n, [&](int at, int off, int count) {
        juce::FloatVectorOperations::add(block.getChannelPointer(ch) + off,
                                         output.getReadPointer(int(std::min<size_t>(ch, 1)), at),
                                         count);
      });
    mixed.store(r + n, std::memory_order_relaxed);
  }

private:
  void run() override {
#if JUCE_ANDROID
    t3k::android::promoteCurrentThread("t3k-ir-tail");
#endif
    juce::ScopedNoDenormals noDenormals;
    while (!threadShouldExit()) {
      const juce::int64 seen = written.load();
      // A chunk the audio thread is about to need is left to the audio thread.
      while (threadedTail.load(std::memory_order_relaxed) &&
             ready.load(std::memory_order_acquire) - mixed.load(std::memory_order_relaxed) >=
                 2 * kIrTailChunk &&
             claim(false)) {
        const bool more = processChunk();
        release();
        if (!more)
          break;
      }
      sleeping.store(true);
      if (written.load() / kIrTailChunk == seen / kIrTailChunk && !threadShouldExit())
        wake.wait();
      sleeping.store(false);
    }
  }

  template <typename Fn>
  static void forRing(juce::int64 pos, int n, Fn&& fn) {
    const int at = static_cast<int>(pos & (kRing - 1));
    const int first = std::min(n, kRing - at);
    if (first > 0)
      fn(at, 0, first);
    if (n > first)
      fn(0, first, n - first);
  }

  bool claim(bool wait) noexcept {
    while (busy.exchange(true, std::memory_order_acquire))
      if (!wait)
        return false;
      else
        std::this_thread::yield();
    return true;
  }

  void release() noexcept { busy.store(false, std::memory_order_release); }

  bool processChunk() noexcept {
    if (written.load(std::memory_order_acquire) - consumed < kIrTailChunk)
      return false;
    const int numChannels = channels.load(std::memory_order_relaxed);
    for (int ch = 0; ch < numChannels; ++ch)
      forRing(consumed, kIrTailChunk,
              [&](int at, int off, int count) { chunk.copyFrom(ch, off, input, ch, at, count); });
    juce::dsp::AudioBlock<float> block(chunk.getArrayOfWritePointers(), size_t(numChannels),
                                       size_t(kIrTailChunk));
    convolver->process(juce::dsp::ProcessContextReplacing<float>(block));
    for (int ch = 0; ch < numChannels; ++ch)
      forRing(consumed + kIrTailSplit, kIrTailChunk,
              [&](int at, int off, int count) { output.copyFrom(ch, at, chunk, ch, off, count); });
    consumed += kIrTailChunk;
    ready.store(consumed + kIrTailSplit, std::memory_order_release);
    return true;
  }

  std::unique_ptr<juce::dsp::Convolution> convolver;
  juce::AudioBuffer<float> input{2, kRing}, output{2, kRing}, chunk{2, kIrTailChunk};
  std::atomic<juce::int64> written{0}, mixed{0}, ready{kIrTailSplit};
  std::atomic<int> channels{2};
  std::atomic<bool> busy{false}, threadedTail{false}, sleeping{false};
  IrTailWake wake;
  juce::int64 consumed = 0;
};
