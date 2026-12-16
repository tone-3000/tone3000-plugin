#include "AudioThread.h"

#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <aaudio/AAudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace t3k::android {

namespace {

// THREAD_PRIORITY_URGENT_AUDIO: the strongest nice an app may take.
constexpr int kUrgentAudioNice = -19;
// Low within the FIFO range: above every normal thread, below the audio
// server's own threads.
constexpr int kFifoPriority = 2;

// The ADPF entry points arrived in API 33; the app runs from API 29, so they
// are looked up rather than linked.
struct Adpf {
  using GetManager = void* (*)();
  using CreateSession = void* (*)(void*, const int32_t*, size_t, int64_t);
  using CloseSession = void (*)(void*);
  using ReportActual = int (*)(void*, int64_t);

  GetManager getManager = nullptr;
  CreateSession createSession = nullptr;
  CloseSession closeSession = nullptr;
  ReportActual reportActual = nullptr;

  Adpf() {
    void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) return;
    getManager = reinterpret_cast<GetManager>(dlsym(lib, "APerformanceHint_getManager"));
    createSession =
        reinterpret_cast<CreateSession>(dlsym(lib, "APerformanceHint_createSession"));
    closeSession =
        reinterpret_cast<CloseSession>(dlsym(lib, "APerformanceHint_closeSession"));
    reportActual = reinterpret_cast<ReportActual>(
        dlsym(lib, "APerformanceHint_reportActualWorkDuration"));
  }

  bool available() const {
    return getManager != nullptr && createSession != nullptr && closeSession != nullptr &&
           reportActual != nullptr;
  }

  static const Adpf& get() {
    static const Adpf adpf;
    return adpf;
  }
};

// The capacity a core needs to count as a performance core: half the
// largest, lowered to the second-largest core's when only one core would
// qualify (a DSP thread confined to one core waits behind anything else
// that runs there).
long performanceFloor(const std::vector<long>& capacity) {
  std::vector<long> ranked(capacity);
  std::sort(ranked.begin(), ranked.end(), std::greater<long>());
  if (ranked.empty() || ranked.front() <= 0) return 0;
  long floor = (ranked.front() + 1) / 2;
  const auto above = [&ranked](long f) {
    return std::count_if(ranked.begin(), ranked.end(), [f](long c) { return c >= f; });
  };
  if (above(floor) < 2 && ranked.size() > 1) floor = std::min(floor, ranked[1]);
  return floor;
}

// Cores ranked by the kernel's cpu_capacity (1024 for the fastest), or by
// their top clock where the kernel does not report it.
struct PerformanceCores {
  cpu_set_t set;
  int count = 0;
  bool all = true;  // every core qualifies: nothing to confine

  PerformanceCores() {
    CPU_ZERO(&set);
    const int cores = std::min(static_cast<int>(sysconf(_SC_NPROCESSORS_CONF)), CPU_SETSIZE);
    std::vector<long> capacity(static_cast<size_t>(std::max(cores, 0)), 0);
    for (int c = 0; c < cores; ++c) {
      const std::string cpu = "/sys/devices/system/cpu/cpu" + std::to_string(c);
      long value = 0;
      if (!(std::ifstream(cpu + "/cpu_capacity") >> value))
        std::ifstream(cpu + "/cpufreq/cpuinfo_max_freq") >> value;
      capacity[static_cast<size_t>(c)] = value;
    }
    const long floor = performanceFloor(capacity);
    for (int c = 0; c < cores; ++c) {
      if (capacity[static_cast<size_t>(c)] < floor) continue;
      CPU_SET(c, &set);
      ++count;
    }
    all = count == cores;
  }
};

const PerformanceCores& performanceCores() {
  static const PerformanceCores cores;
  return cores;
}

}  // namespace

int performanceCoreCount() { return std::max(1, performanceCores().count); }

void keepOnPerformanceCores() {
  const auto& cores = performanceCores();
  if (cores.all || cores.count == 0) return;
  cpu_set_t current;
  CPU_ZERO(&current);
  if (sched_getaffinity(0, sizeof(current), &current) == 0 && CPU_EQUAL(&current, &cores.set))
    return;
  sched_setaffinity(0, sizeof(cores.set), &cores.set);
}

AudioPriority promoteCurrentThread(const char* name) {
  pthread_setname_np(pthread_self(), name);
  // The audio service's threads carry the reset-on-fork flag in the policy.
  const int policy = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
  if (policy == SCHED_FIFO || policy == SCHED_RR) return AudioPriority::fifo;

  sched_param param{};
  param.sched_priority = kFifoPriority;
  if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &param) == 0)
    return AudioPriority::fifo;
  if (setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), kUrgentAudioNice) == 0)
    return AudioPriority::urgentNice;
  return AudioPriority::unchanged;
}

class RealtimeThread::Impl {
 public:
  Impl(const char* name, ThreadRole role, int32_t deviceId, std::function<void()> body)
      : name_(name), role_(role), body_(std::move(body)) {
    if (deviceId != 0 && openStream(deviceId)) {
      std::unique_lock<std::mutex> lock(mutex_);
      if (started_.wait_for(lock, std::chrono::seconds(2), [this] { return claimed_; })) return;
    }
    // No stream, or its callback never came: a normal thread, promoted.
    if (!abandon()) return;  // the callback claimed it after all
    fallback_ = std::thread([this] { run(); });
  }

  ~Impl() {
    if (fallback_.joinable()) fallback_.join();
    {
      std::unique_lock<std::mutex> lock(mutex_);
      finished_.wait(lock, [this] { return done_ || !claimed_; });
    }
    if (stream_ != nullptr) AAudioStream_close(stream_);
  }

  std::atomic<AudioPriority> priority{AudioPriority::pending};

 private:
  bool openStream(int32_t deviceId) {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setDeviceId(builder, deviceId);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setDataCallback(builder, &Impl::callback, this);
    const bool opened = AAudioStreamBuilder_openStream(builder, &stream_) == AAUDIO_OK;
    AAudioStreamBuilder_delete(builder);
    if (!opened) {
      stream_ = nullptr;
      return false;
    }
    return AAudioStream_requestStart(stream_) == AAUDIO_OK;
  }

  // The stream's first callback becomes the thread: it plays one buffer of
  // silence, runs the body, and stops the stream when the body returns.
  static aaudio_data_callback_result_t callback(AAudioStream*, void* user, void* audio,
                                                int32_t frames) {
    auto* self = static_cast<Impl*>(user);
    std::memset(audio, 0, static_cast<size_t>(frames) * sizeof(float));
    {
      std::lock_guard<std::mutex> lock(self->mutex_);
      if (self->claimed_ || self->abandoned_) return AAUDIO_CALLBACK_RESULT_STOP;
      self->claimed_ = true;
    }
    self->started_.notify_all();
    self->run();
    {
      std::lock_guard<std::mutex> lock(self->mutex_);
      self->done_ = true;
    }
    self->finished_.notify_all();
    return AAUDIO_CALLBACK_RESULT_STOP;
  }

  bool abandon() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (claimed_) return false;
    abandoned_ = true;
    return true;
  }

  void run() {
    auto granted = promoteCurrentThread(name_.c_str());
    if (granted == AudioPriority::fifo && role_ == ThreadRole::dsp) {
      sched_param param{};
      sched_getparam(0, &param);
      // Lowering a realtime priority needs no permission; raising one does.
      param.sched_priority = std::max(1, param.sched_priority - 1);
      sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &param);
    }
    priority.store(granted);
    body_();
  }

  std::string name_;
  ThreadRole role_;
  std::function<void()> body_;
  AAudioStream* stream_ = nullptr;
  std::thread fallback_;
  std::mutex mutex_;
  std::condition_variable started_;
  std::condition_variable finished_;
  bool claimed_ = false;
  bool abandoned_ = false;
  bool done_ = false;
};

RealtimeThread::RealtimeThread(const char* name, ThreadRole role, int32_t outputDeviceId,
                               std::function<void()> body)
    : impl_(std::make_unique<Impl>(name, role, outputDeviceId, std::move(body))) {}

RealtimeThread::~RealtimeThread() = default;

AudioPriority RealtimeThread::priority() const { return impl_->priority.load(); }

PerformanceHint::PerformanceHint(const std::vector<pid_t>& threads, int64_t targetNs) {
  const Adpf& adpf = Adpf::get();
  if (!adpf.available() || threads.empty() || targetNs <= 0) return;
  void* manager = adpf.getManager();
  if (manager == nullptr) return;
  std::vector<int32_t> tids(threads.begin(), threads.end());
  session_ = adpf.createSession(manager, tids.data(), tids.size(), targetNs);
}

PerformanceHint::~PerformanceHint() {
  if (session_ != nullptr) Adpf::get().closeSession(session_);
}

void PerformanceHint::reportActual(int64_t actualNs) {
  if (session_ != nullptr && actualNs > 0) Adpf::get().reportActual(session_, actualNs);
}

}  // namespace t3k::android
