#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../benchmark.h"
#include "tuner_ffi.h"
#include <string_view>

#ifdef T3K_YIN_CONTROLS
extern "C" size_t rust_yin(const float*, size_t, float*, size_t, size_t, size_t, double);
size_t cpp_yin(const float*, size_t, float*, size_t, size_t, size_t, double);
enum class Search { blood, cpp, rust };
static Search search = Search::blood;
#endif

// A trap must never look like a fast, correct result via the C++ fallback.
static bool forceFailure = false;
static int searches = 0;
static auto checkedYin(auto samples, auto length, auto yin, auto count, auto... args) {
    ++searches;
    if (forceFailure) {
        // Simulate failure after a partial write. The fallback must recompute every needed lag.
        std::fill_n(yin, count, 0.0f);
        return decltype(t3k_yin(samples, length, yin, count, args...)){0};
    }
    // Keep both controls behind the same failure injection and parity checks.
    const auto lag =
#ifdef T3K_YIN_CONTROLS
        search == Search::cpp ? cpp_yin(samples, length, yin, count, args...) :
        search == Search::rust ? rust_yin(samples, length, yin, count, args...) :
#endif
        t3k_yin(samples, length, yin, count, args...);
    if (!lag)
        std::abort();
    return lag;
}
#define t3k_yin checkedYin
#include "tuner_comparison.h"
#undef t3k_yin

#include <array>
#include <cstdint>
#include <numbers>

namespace {
constexpr std::array rates{44100, 48000, 88200, 96000, 176400, 192000};
constexpr int ticksPerSecond = 30; // UiClock::kHz
constexpr int ticksPerSegment = 12;
constexpr std::array tones{28.0, 30.8677063285, 41.2034446141, 110.0, 440.0, 1174.65907167};
constexpr int toneCount = static_cast<int>(tones.size());
constexpr int ticks = (toneCount + 6) * ticksPerSegment;

std::vector<float> signal(int rate) {
    constexpr double turn = 2.0 * std::numbers::pi;
    const int length = ticksPerSegment * rate / ticksPerSecond;
    std::vector<float> samples(ticks * rate / ticksPerSecond);
    std::uint32_t seed = 127;
    for (int i = 0; i < static_cast<int>(samples.size()); ++i) {
        const int segment = i / length;
        const double t = (i % length) / static_cast<double>(rate);
        seed = seed * 1664525u + 1013904223u;
        const double noise = (seed >> 8) / 8388608.0 - 1.0;
        double x = 0;
        if (segment < toneCount)
            x = 0.3 * std::sin(turn * tones[segment] * t);
        else switch (segment - toneCount) {
            case 0: x = 0.3 * std::sin(turn * (45.0 * t + 750.0 * t * t)); break;
            case 1: x = 0.3 * std::sin(turn * 82.4 * t) + 0.2 * std::sin(turn * 164.8 * t); break;
            case 2: x = 0.3 * noise; break;
            case 3: x = 0.1; break; // Audible level with zero YIN denominator.
            case 4: x = 0.001 * std::sin(turn * 440.0 * t); break;
            case 5: break; // Silence.
        }
        samples[i] = static_cast<float>(x);
    }
    return samples;
}

struct Reading {
    double hz, confidence, db;
};

// Feed one UI interval, then query the detector. Include the ring write,
// snapshot, decimation, gate, analysis and JUCE object round trip. No UI draw.
Reading update(auto& detector, const std::vector<float>& input, int frames, int tick) {
    detector.pushSamples(input.data() + (tick % ticks) * frames, frames);
    detector.expireForBenchmark();
    const auto reading = detector.getReading();
    return {static_cast<double>(reading["frequency"]), static_cast<double>(reading["confidence"]),
            static_cast<double>(reading["level"])};
}

bool check(int rate, const std::vector<float>& input) {
    TunerDetector ref;
    BloodTunerDetector blood;
    ref.prepare(rate);
    blood.prepare(rate);
    searches = 0;
    double hz = 0, confidence = 0, db = 0;
    for (int i = 0; i < ticks; ++i) {
        const auto a = update(ref, input, rate / ticksPerSecond, i);
        const auto b = update(blood, input, rate / ticksPerSecond, i);
        if (!std::isfinite(a.hz + a.confidence + a.db + b.hz + b.confidence + b.db))
            return false;
        hz = std::max(hz, std::abs(a.hz - b.hz));
        confidence = std::max(confidence, std::abs(a.confidence - b.confidence));
        db = std::max(db, std::abs(a.db - b.db));

        // Independently sanity-check stationary tones and no-pitch cases
        // once an entire detector window lies inside the segment.
        if ((i + 1) % ticksPerSegment == 0) {
            const int segment = i / ticksPerSegment;
            if (segment < toneCount && (std::abs(a.hz / tones[segment] - 1.0) > 0.01 || a.confidence < 0.95))
                return false;
            if (segment >= toneCount + 2 && (a.hz != 0 || a.confidence != 0))
                return false;
            if (i == ticks - 1 && a.db != -120)
                return false;
        }
    }
    std::printf("CHECK,tuner/%s,%d,ticks=%d,max_hz=%.9g,max_confidence=%.9g,max_db=%.9g\n",
                forceFailure ? "fallback" : "reading", rate, ticks, hz, confidence, db);
    return searches > 0 && hz == 0 && confidence == 0 && db == 0;
}

void measure(int rate, const std::vector<float>& input) {
    TunerDetector ref;
    BloodTunerDetector blood;
    const int frames = rate / ticksPerSecond;
    auto run = [&](auto& detector, int i) {
        const auto r = update(detector, input, frames, i);
        return static_cast<float>(r.hz + r.confidence + r.db);
    };
    bench::compare("tuner/reading", frames, rate,
                   [&] { ref.prepare(rate); }, [&] { blood.prepare(rate); },
                   [&](int i) { return run(ref, i); }, [&](int i) { return run(blood, i); });
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view backend = argc == 1 ? "blood" : argv[1];
    if (argc > 2)
        return 2;
#ifdef T3K_YIN_CONTROLS
    if (backend == "cpp")
        search = Search::cpp;
    else if (backend == "rust")
        search = Search::rust;
    else
#endif
    if (backend != "blood") {
        std::fprintf(stderr, "Unknown or disabled YIN backend: %s\n", argv[1]);
        return 2;
    }
    std::printf("BACKEND,%s\n", backend.data());
    for (bool failure : {true, false}) {
        forceFailure = failure;
        for (int rate : rates) {
            if (check(rate, signal(rate)))
                continue;
            std::fprintf(stderr, "Tuner check failed at %d Hz (trap %d)\n", rate, t3k_tuner_last_trap_code());
            return 1;
        }
    }
    for (int rate : rates)
        measure(rate, signal(rate));
}
