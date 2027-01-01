#include "UsbDirectAudioDevice.h"

#if JUCE_ANDROID

#include <fcntl.h>
#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

#include <juce_core/juce_core.h>

#include "DspBlockQueue.h"
#include "OutputEnvelope.h"
#include "StreamPlan.h"
#include "UacDescriptors.h"
#include "UsbAudioStream.h"
#include "android/AudioThread.h"
#include "usb/android/UsbfsTransport.h"

namespace t3k {
namespace {

using usb::StreamConfig;
using usb::UsbAudioStream;
using usb::android::UsbfsTransport;

// The stream moves audio in 1 ms URBs whatever the buffer size; the DSP
// runs its own blocks on its own thread (DspBlockQueue joins the two).
// URBs queued ahead per endpoint. A playback URB resubmitted after the ones
// ahead of it have drained misses its period on the wire (a 1 ms gap), and
// a tablet's host controller can report completions 4 to 5 ms apart while
// its cores wake from deep idle. Six keeps 5 ms ahead.
constexpr int kUrbsInFlight = 6;
// The capture ring holds input between its URB and the playback URB that
// takes it. Its fill is read just after a capture URB lands, so a target of
// two URBs (2 ms) leaves a URB of margin for the two to complete in either
// order; four more URBs of room above that absorb a late pump without
// dropping input.
constexpr int kCaptureRingUrbs = 2;
constexpr int kCaptureRingSpareUrbs = 4;
constexpr int kMaxWireChannels = usb::kMaxStreamChannels;
// The buffer sizes desktop drivers offer, and the app's preferred default.
constexpr int kBufferSizes[] = {32, 64, 128, 256, 512, 1024, 2048};
constexpr int kDefaultBufferSize = 128;
// The rates offered, where the device streams at them. (44.1 kHz and its
// multiples do not divide into whole frames per packet.)
const std::vector<uint32_t> kSampleRates = {48000, 96000};
constexpr const char* kTypeName = "USB Direct";

// ---------------------------------------------------------------------------
// Java bridge (android/app .../UsbDirectBridge.java). The activity owns the
// permission prompt; this class only opens the already-permitted device and
// hands over the fd and descriptors.

class UsbDirectBridgeClass : public juce::JNIClassBase {
 public:
  UsbDirectBridgeClass()
      : JNIClassBase("com/TONE3000/TONE3000/UsbDirectBridge", 0, nullptr, 0) {}

  void initialiseFields(JNIEnv* env) override {
    if (getJclass() == nullptr) {
      juce::Logger::writeToLog("USB Direct: Java bridge class not found");
      return;
    }
    openDevice = resolveStaticMethod(env, "openDevice", "()I");
    closeDevice = resolveStaticMethod(env, "closeDevice", "()V");
    isAvailable = resolveStaticMethod(env, "isAvailable", "()Z");
    isReady = resolveStaticMethod(env, "isReady", "()Z");
    deviceName = resolveStaticMethod(env, "deviceName", "()Ljava/lang/String;");
    rawDescriptors = resolveStaticMethod(env, "getRawDescriptors", "()[B");
    builtInSpeakerId = resolveStaticMethod(env, "builtInSpeakerId", "()I");
  }

  jmethodID openDevice = nullptr;
  jmethodID closeDevice = nullptr;
  jmethodID isAvailable = nullptr;
  jmethodID isReady = nullptr;
  jmethodID deviceName = nullptr;
  jmethodID rawDescriptors = nullptr;
  jmethodID builtInSpeakerId = nullptr;
};

UsbDirectBridgeClass gBridge;

bool bridgeReady() {
  return gBridge.getJclass() != nullptr && gBridge.openDevice != nullptr;
}

int openJavaDevice() {
  if (!bridgeReady()) return -1;
  auto* env = juce::getEnv();
  if (env == nullptr) return -1;
  const jint fd = env->CallStaticIntMethod(gBridge.getJclass(), gBridge.openDevice);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    return -1;
  }
  return fd;
}

void closeJavaDevice() {
  if (!bridgeReady()) return;
  auto* env = juce::getEnv();
  if (env == nullptr) return;
  env->CallStaticVoidMethod(gBridge.getJclass(), gBridge.closeDevice);
  if (env->ExceptionCheck()) env->ExceptionClear();
}

int javaBuiltInSpeakerId() {
  if (!bridgeReady() || gBridge.builtInSpeakerId == nullptr) return 0;
  auto* env = juce::getEnv();
  if (env == nullptr) return 0;
  const jint id = env->CallStaticIntMethod(gBridge.getJclass(), gBridge.builtInSpeakerId);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return id;
}

bool javaBoolean(jmethodID method) {
  if (!bridgeReady() || method == nullptr) return false;
  auto* env = juce::getEnv();
  if (env == nullptr) return false;
  const jboolean yes = env->CallStaticBooleanMethod(gBridge.getJclass(), method);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  return yes == JNI_TRUE;
}

bool javaDeviceAvailable() { return javaBoolean(gBridge.isAvailable); }

// Message thread only.
std::function<void()> gReadyCallback;

juce::String javaDeviceName() {
  if (!bridgeReady()) return {};
  auto* env = juce::getEnv();
  if (env == nullptr) return {};
  auto name = static_cast<jstring>(
      env->CallStaticObjectMethod(gBridge.getJclass(), gBridge.deviceName));
  if (env->ExceptionCheck() || name == nullptr) {
    env->ExceptionClear();
    return {};
  }
  const char* utf = env->GetStringUTFChars(name, nullptr);
  juce::String result(utf != nullptr ? utf : "");
  if (utf != nullptr) env->ReleaseStringUTFChars(name, utf);
  env->DeleteLocalRef(name);
  return result;
}

std::vector<uint8_t> javaDescriptors() {
  if (!bridgeReady()) return {};
  auto* env = juce::getEnv();
  if (env == nullptr) return {};
  auto array = static_cast<jbyteArray>(
      env->CallStaticObjectMethod(gBridge.getJclass(), gBridge.rawDescriptors));
  if (env->ExceptionCheck() || array == nullptr) {
    env->ExceptionClear();
    return {};
  }
  const jsize len = env->GetArrayLength(array);
  std::vector<uint8_t> out(static_cast<size_t>(len));
  if (len > 0) env->GetByteArrayRegion(array, 0, len, reinterpret_cast<jbyte*>(out.data()));
  env->DeleteLocalRef(array);
  return out;
}

// ---------------------------------------------------------------------------
// The device

class UsbDirectAudioIODevice final : public juce::AudioIODevice,
                                     public UsbAudioStream::Callback,
                                     private juce::Timer {
 public:
  explicit UsbDirectAudioIODevice(const juce::String& deviceName)
      : juce::AudioIODevice(deviceName, kTypeName) {
    // The channel lists and rates are read before open(): learn them from
    // the descriptors now, without claiming anything. The bus speed is not
    // known until the device is open, so this goes by the likely one.
    usb::ConfigTree tree;
    const auto raw = javaDescriptors();
    if (!usb::parseConfig(raw.data(), raw.size(), tree)) return;
    const usb::UsbSpeed speed = usb::likelySpeed(tree);
    for (uint32_t rate : usb::streamableRates(tree, speed, kSampleRates))
      sampleRates_.add(static_cast<double>(rate));
    StreamConfig probe;
    std::string ignored;
    if (!sampleRates_.isEmpty() &&
        usb::planStream(tree, speed, static_cast<uint32_t>(sampleRates_[0]), probe, ignored)) {
      captureChannels_ = probe.capture.channels;
      playbackChannels_ = probe.playback.channels;
    }
  }

  ~UsbDirectAudioIODevice() override {
    stopTimer();
    close();
  }

  juce::StringArray getOutputChannelNames() override {
    juce::StringArray names;
    for (int i = 0; i < playbackChannels_; ++i) names.add("Output " + juce::String(i + 1));
    return names;
  }
  juce::StringArray getInputChannelNames() override {
    juce::StringArray names;
    for (int i = 0; i < captureChannels_; ++i) names.add("Input " + juce::String(i + 1));
    return names;
  }

  juce::Array<double> getAvailableSampleRates() override {
    // A device with no stream this driver can run still lists a rate, so
    // that open() is reached and says why.
    if (sampleRates_.isEmpty()) return {static_cast<double>(kSampleRates.front())};
    return sampleRates_;
  }

  juce::Array<int> getAvailableBufferSizes() override {
    juce::Array<int> sizes;
    for (int size : kBufferSizes) sizes.add(size);
    return sizes;
  }

  int getDefaultBufferSize() override { return kDefaultBufferSize; }

  // open() on a device that is open already (a new buffer size or sample
  // rate) keeps the connection and the interfaces; close() gives the
  // device back to Android.
  juce::String open(const juce::BigInteger& inputChannels,
                    const juce::BigInteger& outputChannels, double sampleRate,
                    int bufferSizeSamples) override {
    closeStream();
    const juce::String error = openDevice(inputChannels, outputChannels, sampleRate,
                                          bufferSizeSamples);
    lastError_ = error;
    if (error.isNotEmpty()) {
      // With the descriptors, so that a log is enough to reproduce an
      // interface this driver cannot run.
      const auto raw = javaDescriptors();
      juce::Logger::writeToLog("USB Direct: open failed: " + error + "; descriptors " +
                               juce::String::toHexString(raw.data(), static_cast<int>(raw.size()),
                                                         0));
      close();
    }
    return error;
  }

  void close() override {
    closeStream();
    releaseDevice();
  }

  bool isOpen() override { return open_; }

  void start(juce::AudioIODeviceCallback* callback) override {
    if (!open_ || playing_) return;
    callback_.store(callback);
    if (callback != nullptr) callback->audioDeviceAboutToStart(this);
    queue_->reset();
    stopRequested_.store(false);
    lost_.store(false);
    xruns_.store(0);
    lateBlocks_.store(0);
    heldBreaks_ = {};
    reportedXruns_ = 0;
    priorityChecked_ = false;
    // Silent until the capture ring has aligned (64 URBs) and that input
    // has come through the queue, then a 10 ms ramp in.
    envelope_.start(static_cast<int>(sampleRate_ * 0.08) + queue_->latencyFrames(),
                    static_cast<int>(sampleRate_ / 100.0));
    // The threads' silent streams go to the speaker: the USB output Android
    // still lists is this device, whose fast tracks are not ours to use.
    const int speaker = javaBuiltInSpeakerId();
    // The DSP thread first, so it is waiting when the pump's first URBs
    // arrive. The pump starts the stream itself, so no URB completes
    // before there is a thread to reap it.
    dsp_ = std::make_unique<android::RealtimeThread>("t3k-usb-dsp", android::ThreadRole::dsp,
                                                     speaker, [this] { dspLoop(); });
    pump_ = std::make_unique<android::RealtimeThread>("t3k-usb-pump", android::ThreadRole::io,
                                                      speaker, [this] { pumpLoop(); });
    playing_ = true;
    startTimer(1000);
  }

  void stop() override {
    if (!playing_) {
      callback_.store(nullptr);
      return;
    }
    // Ramp out and let the silence reach the device before the stream
    // stops, so stopping never cuts the signal. (A device that has gone
    // takes nothing more.)
    envelope_.fadeOut();
    const auto fadeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!envelope_.silent() && !lost_.load() &&
           std::chrono::steady_clock::now() < fadeDeadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (envelope_.silent())
      std::this_thread::sleep_for(std::chrono::milliseconds(kUrbsInFlight + 1));
    stopRequested_.store(true);
    pump_.reset();  // the pump stops the stream on its way out
    dspWake_.release();
    dsp_.reset();
    stopTimer();
    reportTrouble(/*closing=*/true);
    playing_ = false;
    if (auto* callback = callback_.exchange(nullptr)) callback->audioDeviceStopped();
  }

  bool isPlaying() override { return playing_; }

  juce::String getLastError() override { return lastError_; }

  int getCurrentBufferSizeSamples() override { return bufferFrames_; }
  double getCurrentSampleRate() override { return sampleRate_; }
  int getCurrentBitDepth() override {
    return std::min<int>(config_.playback.bitResolution, 24);
  }

  juce::BigInteger getActiveOutputChannels() const override {
    return maskFromChannels(outputMap_);
  }
  juce::BigInteger getActiveInputChannels() const override {
    return maskFromChannels(inputMap_);
  }

  // Estimates (the converters are not reported by the device): input is the
  // capture URB, the capture ring's target and the input converter; output
  // is the block queue, the playback URBs ahead of it and the output
  // converter.
  int getInputLatencyInSamples() override {
    return (1 + kCaptureRingUrbs) * urbFrames_ + converterFrames();
  }
  int getOutputLatencyInSamples() override {
    const int queued = queue_ != nullptr ? queue_->latencyFrames() : 2 * bufferFrames_;
    return queued + kUrbsInFlight * urbFrames_ + converterFrames();
  }

  int getXRunCount() const noexcept override { return xruns_.load(); }

 private:
  // Open the device, put it into the planned state and build the stream.
  // Returns the reason when any step fails; the caller closes.
  juce::String openDevice(const juce::BigInteger& inputChannels,
                          const juce::BigInteger& outputChannels, double sampleRate,
                          int bufferSizeSamples) {
    if (!bridgeReady()) return "USB Direct bridge is not initialised";
    if (transport_ != nullptr && (lost_.load() || transport_->deviceGone())) releaseDevice();
    if (transport_ == nullptr) {
      const int javaFd = openJavaDevice();
      if (javaFd < 0) return "USB audio device unavailable (is it attached and permitted?)";
      // Our own descriptor on the device: Android closes its one the moment
      // the device is unplugged, whatever the pump is doing with it.
      fd_ = ::fcntl(javaFd, F_DUPFD_CLOEXEC, 0);
      if (fd_ < 0) return "could not open the USB audio device";
      transport_ = std::make_unique<UsbfsTransport>(fd_);
    }

    const auto raw = javaDescriptors();
    if (raw.empty() || !usb::parseConfig(raw.data(), raw.size(), tree_))
      return "could not read the USB descriptors";
    usb::UsbSpeed speed = usb::likelySpeed(tree_);
    transport_->speed(speed);
    std::string why;
    if (!usb::planStream(tree_, speed, static_cast<uint32_t>(sampleRate), config_, why))
      return juce::String(why);
    if (!takeDevice()) return "could not take the USB audio device from Android";
    // Now that the device answers: the rates its clock really has.
    sampleRates_.clear();
    for (uint32_t rate : usb::clockRates(*transport_, config_,
                                         usb::streamableRates(tree_, speed, kSampleRates)))
      sampleRates_.add(static_cast<double>(rate));
    configured_ = true;
    if (!usb::startDevice(*transport_, config_, why)) return juce::String(why);

    sampleRate_ = sampleRate;
    captureChannels_ = config_.capture.channels;
    playbackChannels_ = config_.playback.channels;
    inputMap_ = channelsFromMask(inputChannels, captureChannels_);
    outputMap_ = channelsFromMask(outputChannels, playbackChannels_);
    bufferFrames_ = closestBufferSize(bufferSizeSamples);
    inputBuffer_.setSize(captureChannels_, bufferFrames_);
    outputBuffer_.setSize(playbackChannels_, bufferFrames_);
    inBlock_.assign(static_cast<size_t>(bufferFrames_ * captureChannels_), 0.0f);
    outBlock_.assign(static_cast<size_t>(bufferFrames_ * playbackChannels_), 0.0f);

    UsbAudioStream::Options options;
    options.urbsInFlight = kUrbsInFlight;
    options.ringTargetFrames = static_cast<size_t>(kCaptureRingUrbs * config_.framesPerMs());
    options.ringFrames = static_cast<size_t>((kCaptureRingUrbs + kCaptureRingSpareUrbs) *
                                             config_.framesPerMs());
    options.nowNs = [] { return static_cast<uint64_t>(nowNs()); };
    stream_ = std::make_unique<UsbAudioStream>(config_, options, *transport_, *this);
    urbFrames_ = stream_->callbackFrames();
    queue_ = std::make_unique<usb::DspBlockQueue>(captureChannels_, playbackChannels_,
                                                  bufferFrames_, urbFrames_ + 1);
    open_ = true;
    juce::Logger::writeToLog(describeOpen());
    return {};
  }

  // Stop, and leave the device idle; the connection and interfaces stay.
  void closeStream() {
    stop();
    if (transport_ != nullptr && configured_) usb::idleDevice(*transport_, config_);
    configured_ = false;
    stream_.reset();
    queue_.reset();
    open_ = false;
  }

  // Take the device's audio from Android: every audio interface, since the
  // kernel's driver loses the whole sound card with the first of them. The
  // stream needs its own three; the rest (MIDI, say) may refuse.
  bool takeDevice() {
    if (held_) return true;
    const auto needed = usb::streamInterfaces(config_);
    for (int interface : tree_.audioInterfaces()) {
      const bool taken = transport_->claim(interface);
      if (!taken && std::find(needed.begin(), needed.end(), interface) != needed.end()) {
        usb::android::returnAudioToKernel(*transport_, tree_);
        return false;
      }
    }
    held_ = true;
    return true;
  }

  // Give the device back to Android's audio stack and let go of it.
  void releaseDevice() {
    if (transport_ != nullptr && held_) {
      usb::android::returnAudioToKernel(*transport_, tree_);
      if (!transport_->deviceGone() && !lost_.load() &&
          !transport_->hasDriver(config_.controlInterface))
        juce::Logger::writeToLog("USB Direct: Android did not take the device back");
    }
    held_ = false;
    transport_.reset();
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
    closeJavaDevice();
  }

  // The one line a clean session leaves: what was opened and how it runs.
  // With an interface nobody here has, a report starts from it.
  juce::String describeOpen() const {
    const auto side = [](const usb::WireFormat& f) {
      return juce::String(static_cast<int>(f.channels)) + " x " +
             juce::String(static_cast<int>(f.bitResolution)) + " bit";
    };
    const StreamConfig& c = config_;
    return "USB Direct: open " + getName() + ", " +
           (c.uac == usb::UacVersion::uac2 ? "UAC2" : "UAC1") +
           (c.speed == usb::UsbSpeed::high ? " high speed, " : " full speed, ") +
           juce::String(sampleRate_, 0) + " Hz, in " + side(c.capture) + ", out " +
           side(c.playback) + ", pacing " +
           (c.playbackSynchronous ? "synchronous"
                                  : c.feedbackEndpoint != 0 ? "by feedback" : "follows capture") +
           ", " + juce::String(bufferFrames_) + "-frame blocks";
  }

  static int closestBufferSize(int requested) {
    if (requested <= 0) return kDefaultBufferSize;
    int best = kBufferSizes[0];
    for (int size : kBufferSizes)
      if (std::abs(size - requested) < std::abs(best - requested)) best = size;
    return best;
  }

  static std::vector<int> channelsFromMask(const juce::BigInteger& mask, int wireChannels) {
    std::vector<int> channels;
    for (int i = 0; i < wireChannels; ++i)
      if (mask[i]) channels.push_back(i);
    if (channels.empty())
      for (int i = 0; i < wireChannels; ++i) channels.push_back(i);
    return channels;
  }

  static juce::BigInteger maskFromChannels(const std::vector<int>& channels) {
    juce::BigInteger mask;
    for (int ch : channels) mask.setBit(ch);
    return mask;
  }

  int converterFrames() const { return static_cast<int>(sampleRate_ / 1000.0); }

  // Stream callback, on the pump thread once per URB: trade the URB's audio
  // with the queue and wake the DSP when a block is waiting. No DSP here,
  // so the pump always gets back to the URBs in time.
  void process(const float* in, int, float* out, int, int frames) override {
    const bool blockReady = queue_->exchange(in, out, frames);
    envelope_.apply(out, frames, playbackChannels_);
    if (blockReady) dspWake_.release();
  }

  static int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  // The DSP thread: one JUCE callback per block, at the selected buffer
  // size, with the queue's slack as its deadline. It runs on the
  // performance cores, and ADPF is asked to finish each block in half its
  // period: a target of the whole period lets the clock fall until an
  // average block fills it, and then every heavier block is late.
  void dspLoop() {
    const auto blockNs =
        static_cast<int64_t>(1.0e9 * bufferFrames_ / std::max(1.0, sampleRate_));
    android::PerformanceHint hint({static_cast<pid_t>(gettid())}, blockNs / 2);

    const int inWire = captureChannels_;
    const int outWire = playbackChannels_;
    const int inChannels = static_cast<int>(inputMap_.size());
    const int outChannels = static_cast<int>(outputMap_.size());
    std::array<const float*, kMaxWireChannels> ins{};
    std::array<float*, kMaxWireChannels> outs{};
    for (int ch = 0; ch < inChannels; ++ch)
      ins[static_cast<size_t>(ch)] = inputBuffer_.getReadPointer(ch);
    for (int ch = 0; ch < outChannels; ++ch)
      outs[static_cast<size_t>(ch)] = outputBuffer_.getWritePointer(ch);

    while (true) {
      dspWake_.acquire();
      if (stopRequested_.load()) break;
      android::keepOnPerformanceCores();
      while (queue_->takeBlock(inBlock_.data())) {
        const auto blockStart = std::chrono::steady_clock::now();
        for (int ch = 0; ch < inChannels; ++ch) {
          const float* src = inBlock_.data() + inputMap_[static_cast<size_t>(ch)];
          float* dst = inputBuffer_.getWritePointer(ch);
          for (int f = 0; f < bufferFrames_; ++f) dst[f] = src[f * inWire];
        }
        // Through the pointers: AudioBuffer::clear() skips a buffer it
        // believes is still clear, and it cannot see writes made this way.
        for (int ch = 0; ch < outChannels; ++ch)
          std::fill_n(outs[static_cast<size_t>(ch)], bufferFrames_, 0.0f);
        if (auto* callback = callback_.load()) {
          juce::AudioIODeviceCallbackContext context;
          callback->audioDeviceIOCallbackWithContext(ins.data(), inChannels, outs.data(),
                                                     outChannels, bufferFrames_, context);
        }
        std::fill(outBlock_.begin(), outBlock_.end(), 0.0f);
        for (int ch = 0; ch < outChannels; ++ch) {
          const float* src = outputBuffer_.getReadPointer(ch);
          float* dst = outBlock_.data() + outputMap_[static_cast<size_t>(ch)];
          for (int f = 0; f < bufferFrames_; ++f) dst[f * outWire] = src[f];
        }
        queue_->putBlock(outBlock_.data());

        hint.reportActual(std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - blockStart)
                              .count());
      }
    }
  }

  // The pump starts the stream, reaps and resubmits every URB, and stops
  // the stream on its way out. It does no DSP, but a late resubmit is a gap
  // on the wire, so it ranks above the DSP thread.
  void pumpLoop() {
    if (!stream_->start()) {
      lost_.store(true);
      return;
    }
    // A device's first packets after it starts streaming come short, and
    // the capture ring is empty until it is aligned. That all happens under
    // the start's silence: breaks are counted from when the stream settles.
    bool counting = false;
    uint64_t breaksBase = 0;
    uint64_t lateBase = 0;
    while (!stopRequested_.load()) {
      bool progressed = false;
      for (int i = 0; i < 16 && !stopRequested_.load(); ++i) {
        if (!stream_->pumpOnce(0)) break;
        progressed = true;
      }
      if (!progressed && !stream_->pumpOnce(50) && !stream_->running()) {
        lost_.store(true);  // unplugged
        break;
      }
      const uint64_t late = queue_->lateChunks();
      if (!counting && stream_->settled()) {
        counting = true;
        breaksBase = streamBreaks();
        lateBase = late;
      }
      if (counting) {
        lateBlocks_.store(static_cast<int>(late - lateBase), std::memory_order_relaxed);
        xruns_.store(static_cast<int>(streamBreaks() - breaksBase + late - lateBase),
                     std::memory_order_relaxed);
      }
    }
    stream_->stop();
  }

  // Pump thread: the breaks the stream has counted, on the wire and in the
  // capture ring.
  uint64_t streamBreaks() const {
    const auto& capture = stream_->captureStats();
    const auto& playback = stream_->playbackStats();
    return capture.xruns + playback.xruns + capture.ringOverruns + playback.ringUnderruns;
  }

  void timerCallback() override {
    // Unplugged, or the stream would not start: tell the app and stop.
    if (lost_.load() && playing_) {
      juce::Logger::writeToLog("USB Direct: the device stopped responding");
      if (auto* callback = callback_.load())
        callback->audioDeviceError("The USB audio device was disconnected");
      stop();
      return;
    }
    reportTrouble(/*closing=*/false);
  }

  // A stream that runs cleanly writes nothing more to the log. Breaks get
  // a line, at most one every ten seconds, that says how many were DSP
  // blocks finishing late and how many happened on the USB side; threads
  // the system refused realtime scheduling get one, since on such a device
  // every break follows from it.
  //
  // An interface that is unplugged fails some tens of transfers before it
  // is known to be gone. Those are not breaks in the audio, so a count is
  // held for one timer period before it is reported, and dropped when the
  // loss follows it.
  void reportTrouble(bool closing) {
    if (!priorityChecked_ && pump_ != nullptr && dsp_ != nullptr &&
        pump_->priority() != android::AudioPriority::pending &&
        dsp_->priority() != android::AudioPriority::pending) {
      priorityChecked_ = true;
      if (pump_->priority() != android::AudioPriority::fifo ||
          dsp_->priority() != android::AudioPriority::fifo)
        juce::Logger::writeToLog("USB Direct: the audio threads run without realtime priority");
    }
    if (lost_.load()) return;
    const Breaks counted{xruns_.load(), lateBlocks_.load()};
    const Breaks breaks = closing ? counted : std::exchange(heldBreaks_, counted);
    const int xruns = breaks.xruns;
    const int late = std::min(breaks.late, xruns);
    const auto time = juce::Time::getMillisecondCounter();
    if (xruns == reportedXruns_ || (!closing && time - reportedAtMs_ < 10000)) return;
    juce::Logger::writeToLog("USB Direct: xruns so far " + juce::String(xruns) + " (" +
                             juce::String(late) + " late DSP blocks, " +
                             juce::String(xruns - late) + " on USB)");
    reportedXruns_ = xruns;
    reportedAtMs_ = time;
  }

  StreamConfig config_;
  std::unique_ptr<UsbfsTransport> transport_;
  std::unique_ptr<UsbAudioStream> stream_;
  std::unique_ptr<usb::DspBlockQueue> queue_;
  std::unique_ptr<android::RealtimeThread> pump_;
  std::unique_ptr<android::RealtimeThread> dsp_;
  std::counting_semaphore<> dspWake_{0};
  std::atomic<bool> stopRequested_{false};
  // The pump found the device gone (or could not start the stream).
  std::atomic<bool> lost_{false};
  usb::OutputEnvelope envelope_;
  std::atomic<juce::AudioIODeviceCallback*> callback_{nullptr};

  // Published by the pump once the stream has settled: breaks in the audio
  // since, and the DSP blocks among them that finished late.
  std::atomic<int> xruns_{0};
  std::atomic<int> lateBlocks_{0};
  // Message thread (reportTrouble).
  struct Breaks {
    int xruns = 0;
    int late = 0;
  };
  Breaks heldBreaks_;
  int reportedXruns_ = 0;
  juce::uint32 reportedAtMs_ = 0;
  bool priorityChecked_ = false;

  std::vector<int> inputMap_{0, 1};
  std::vector<int> outputMap_{0, 1};
  // DSP thread only, sized by open().
  juce::AudioBuffer<float> inputBuffer_;
  juce::AudioBuffer<float> outputBuffer_;
  std::vector<float> inBlock_;
  std::vector<float> outBlock_;
  int captureChannels_ = 2;
  int playbackChannels_ = 2;
  int bufferFrames_ = kDefaultBufferSize;
  int urbFrames_ = 48;
  double sampleRate_ = 48000.0;
  juce::Array<double> sampleRates_;
  int fd_ = -1;
  usb::ConfigTree tree_;
  bool held_ = false;        // the device's audio interfaces are claimed
  bool configured_ = false;  // the device is in config_'s altsettings
  bool open_ = false;
  bool playing_ = false;
  juce::String lastError_;
};

}  // namespace

bool usbDirectReady() { return javaBoolean(gBridge.isReady); }

void setUsbDirectReadyCallback(std::function<void()> callback) {
  gReadyCallback = std::move(callback);
}

// ---------------------------------------------------------------------------
// Device type

UsbDirectAudioIODeviceType::UsbDirectAudioIODeviceType()
    : juce::AudioIODeviceType(kTypeName) {}

void UsbDirectAudioIODeviceType::scanForDevices() {
  available_ = javaDeviceAvailable();
  deviceName_ = available_ ? javaDeviceName() : juce::String();
  if (!available_) {
    // Keep a stable name so a remembered "USB Direct" setup still matches
    // when the device is replugged.
    deviceName_ = "USB audio device";
  }
}

juce::StringArray UsbDirectAudioIODeviceType::getDeviceNames(bool) const {
  return available_ ? juce::StringArray(deviceName_) : juce::StringArray();
}

int UsbDirectAudioIODeviceType::getDefaultDeviceIndex(bool) const { return 0; }

int UsbDirectAudioIODeviceType::getIndexOfDevice(juce::AudioIODevice* device, bool) const {
  return device != nullptr && device->getTypeName() == getTypeName() ? 0 : -1;
}

juce::AudioIODevice* UsbDirectAudioIODeviceType::createDevice(
    const juce::String& outputDeviceName, const juce::String& inputDeviceName) {
  if (!available_ || (outputDeviceName.isEmpty() && inputDeviceName.isEmpty()))
    return nullptr;
  return new UsbDirectAudioIODevice(deviceName_);
}

}  // namespace t3k

// ---------------------------------------------------------------------------
// JNI: bind the kernel's audio driver to a device that has none. An app
// that is killed while it holds the device leaves it that way, and Android
// then has an audio device it cannot open. The activity calls this as it
// starts, before any audio does.

extern "C" JNIEXPORT void JNICALL
Java_com_TONE3000_TONE3000_UsbDirectBridge_nativeRestoreKernelDriver(JNIEnv* env, jclass, jint fd,
                                                                     jbyteArray descriptors) {
  if (fd < 0 || descriptors == nullptr) return;
  const jsize length = env->GetArrayLength(descriptors);
  std::vector<uint8_t> raw(static_cast<size_t>(length));
  if (length > 0)
    env->GetByteArrayRegion(descriptors, 0, length, reinterpret_cast<jbyte*>(raw.data()));
  t3k::usb::ConfigTree tree;
  if (!t3k::usb::parseConfig(raw.data(), raw.size(), tree)) return;
  t3k::usb::android::UsbfsTransport transport(fd);
  for (int interface : tree.audioInterfaces(/*controlOnly=*/true)) {
    if (transport.hasDriver(interface)) continue;
    t3k::usb::android::returnAudioToKernel(transport, tree);
    return;
  }
}

extern "C" JNIEXPORT void JNICALL
Java_com_TONE3000_TONE3000_UsbDirectBridge_nativeDeviceReady(JNIEnv*, jclass) {
  // From the activity's resume or a plug event: let it finish first.
  juce::MessageManager::callAsync([] {
    if (t3k::gReadyCallback) t3k::gReadyCallback();
  });
}

#endif  // JUCE_ANDROID
