#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../benchmark.h"
#ifdef T3K_COMPACT_CPP
#include "compact.h"
#else
#include "adapter.h"
#endif
#include "ChainDomain.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace {
#ifdef T3K_COMPACT_CPP
using Candidate = resampling::CompactBoundary;
constexpr auto candidateName = "compact_cpp";
constexpr auto casePrefix = "compact_cpp/";
#else
using Candidate = resampling::BloodBoundary;
constexpr auto candidateName = "blood";
constexpr auto casePrefix = "";
#endif

constexpr int maxBlock = 8192;
constexpr std::array rates{44100, 48000, 88200, 96000, 176400, 192000};
using Stereo = std::array<std::vector<float>, 2>;

void identity(float** in, float** out, int frames) {
    for (int c = 0; c < 2; ++c)
        if (in[c] != out[c])
            std::memcpy(out[c], in[c], frames * sizeof(float));
}

// Production drops the boundary at 48 kHz. Both paths call the same chain
// function directly at that rate. The bypass row runs no converter.
struct Reference {
    ChainBoundaryResampler boundary{kChainBaseSampleRate};
    bool bypass = false;

    void Reset(int rate, int maxFrames) {
        bypass = rate == kChainBaseSampleRate;
        if (!bypass)
            boundary.Reset(rate, maxFrames);
    }

    int GetLatency() const { return bypass ? 0 : boundary.GetLatency(); }

    std::size_t instanceBytes(int rate) const {
        if (bypass)
            return sizeof(*this);
        // Pinned WDL_HeapBuf::Resize rounds a new allocation in 4096-byte
        // pages, reserving 96 bytes for the allocator. Include the slack.
        auto capacity = [](std::size_t bytes) {
            const auto extraPages = std::max<std::size_t>(1, bytes / 8192);
            return ((bytes + 96) / 4096 + extraPages) * 4096 - 96;
        };
        const auto middle = static_cast<int>(std::ceil(maxBlock / (rate / kChainBaseSampleRate)));
        return sizeof(*this) + 2 * sizeof(ChainBoundaryResampler::LanczosResampler)
            + capacity(2 * maxBlock * sizeof(float)) + 2 * capacity(2 * middle * sizeof(float))
            + 3 * capacity(2 * sizeof(float*));
    }

    bool ProcessBlock(float** in, float** out, int n, ChainBoundaryResampler::BlockProcessFunc process) {
        if (bypass)
            process(in, out, n);
        else
            boundary.ProcessBlock(in, out, n, std::move(process));
        return true;
    }
};

Stereo noise(int frames) {
    std::uint32_t seed = 127;
    Stereo data;
    for (auto& ch : data) {
        ch.resize(frames);
        for (auto& sample : ch) {
            seed = seed * 1664525u + 1013904223u;
            sample = static_cast<float>(seed >> 8) / 8388608.f - 1.f;
        }
    }
    return data;
}

int peak(const std::vector<float>& y) {
    const auto strongest = std::max_element(y.begin(), y.end(),
        [](float a, float b) { return std::abs(a) < std::abs(b); });
    return static_cast<int>(strongest - y.begin());
}

bool check(int rate) {
    Reference reference;
    Candidate candidate;
    reference.Reset(rate, maxBlock);
    candidate.Reset(rate, maxBlock);
    if (reference.GetLatency() != candidate.GetLatency())
        return false;

    float worst = 0, middleWorst = 0;
    int checked = 0;
    Stereo a, b, middleA, middleB;
    auto compare = [&](Stereo& signal, bool inPlace) {
        const int n = static_cast<int>(signal[0].size());
        if (inPlace) {
            a = b = signal;
        } else {
            // A missing destination write must fail even on the 48 kHz bypass.
            for (auto& channel : a)
                channel.assign(n, std::numeric_limits<float>::quiet_NaN());
            b = a;
        }
        std::vector<int> countsA, countsB;
        auto render = [&](auto& boundary, Stereo& data, Stereo& middle, std::vector<int>& counts) {
            for (auto& channel : middle)
                channel.clear();
            float* src[] = {signal[0].data(), signal[1].data()};
            float* dst[] = {data[0].data(), data[1].data()};
            return boundary.ProcessBlock(inPlace ? dst : src, dst, n, [&](float** x, float** y, int count) {
                counts.push_back(count);
                for (int c = 0; c < 2; ++c)
                    middle[c].insert(middle[c].end(), x[c], x[c] + count);
                identity(x, y, count);
            });
        };
        if (!render(reference, a, middleA, countsA) || !render(candidate, b, middleB, countsB)
            || countsA != countsB)
            return false;
        auto compareChannel = [](const auto& x, const auto& y, float& error) {
            for (std::size_t i = 0; i < x.size(); ++i) {
                const auto delta = std::abs(x[i] - y[i]);
                if (!std::isfinite(delta))
                    return false;
                error = std::max(error, delta);
            }
            return true;
        };
        for (int c = 0; c < 2; ++c) {
            if (rate == 48000 && std::memcmp(b[c].data(), signal[c].data(), n * sizeof(float)) != 0)
                return false;
            if (!compareChannel(middleA[c], middleB[c], middleWorst) || !compareChannel(a[c], b[c], worst))
                return false;
        }
        checked += n;
        return true;
    };

    // Processor.cpp locates the actual peak. GetLatency only measures prefill.
    Stereo impulse{std::vector<float>(256), std::vector<float>(256)};
    impulse[0][0] = 1.f;
    if (!compare(impulse, false))
        return false;
    const int delay = peak(a[0]);
    if (delay != peak(b[0]) || b[0][delay] == 0.f ||
        std::any_of(b[1].begin(), b[1].end(), [](float x) { return x != 0.f; }))
        return false;

    // Cross the reference's 131072-frame ring wrap on both passes.
    const auto input = noise(16384);
    Stereo block;
    while (checked < 540000) {
        for (int n : {1, 2, 3, 5, 7, 17, 31, 64, 127, 128, 147, 255, 512, 1023, 8192}) {
            const int start = checked % 8192;
            for (int c = 0; c < 2; ++c)
                block[c].assign(input[c].begin() + start, input[c].begin() + start + n);
            if (!compare(block, true))
                return false;
        }
    }
    reference.Reset(rate, maxBlock);
    candidate.Reset(rate, maxBlock);
    Stereo silence{std::vector<float>(256), std::vector<float>(256)};
    if (!compare(silence, false) || b != silence || !compare(block, true) || !compare(block, false))
        return false;

    std::printf("CHECK,%sresampling/stereo,%d,frames=%d,prefill=%d,peak=%d,mid_abs=%.8g,max_abs=%.8g\n",
                casePrefix, rate, checked, candidate.GetLatency(), delay, middleWorst, worst);
    // Both wrappers exist even for the bypass control. No dynamic buffers
    // are allocated there. Shared table storage is counted once per binary.
    constexpr auto tableBytes = 2 * 8193 * 24 * sizeof(float);
    std::printf("RESOURCE,resampling/stereo,%d,max_frames=%d,cpp_instance_bytes=%zu,%s_instance_bytes=%zu,"
                "cpp_shared_table_bytes=%zu,%s_shared_table_bytes=0\n",
                rate, maxBlock, reference.instanceBytes(rate), candidateName, candidate.instanceBytes(),
                tableBytes, candidateName);
    return worst <= 2.e-6f && middleWorst <= 2.e-6f;
}

// Measure an out-of-band tone independently of the sample-by-sample check.
// A 30 kHz input aliases to 18 kHz at the inner 48 kHz rate. Report that
// residual rather than equating agreement with a stronger anti-alias filter.
bool checkFold(int rate) {
    constexpr double tau = 6.283185307179586;
    auto measure = [&](auto& boundary) {
        boundary.Reset(rate, 512);
        double re = 0, im = 0;
        int k = 0;
        for (int offset = 0; k < 4800; offset += 512) {
            float left[512], right[512]{};
            float* block[] = {left, right};
            for (int i = 0; i < 512; ++i)
                left[i] = static_cast<float>(std::sin(tau * 30000 * (offset + i) / rate));
            if (!boundary.ProcessBlock(block, block, 512, [&](float** x, float** y, int count) {
                for (int i = 0; i < count; ++i, ++k) {
                    if (k >= 704 && k < 4800) {
                        const double phase = tau * 18000 * k / 48000;
                        re += x[0][i] * std::cos(phase);
                        im += x[0][i] * std::sin(phase);
                    }
                }
                identity(x, y, count);
            }))
                return -1.0;
        }
        return 2 * std::hypot(re, im) / 4096;
    };
    Reference ref;
    Candidate candidate;
    const auto a = measure(ref), b = measure(candidate);
    std::printf("FOLD,%d,cpp_amplitude=%.8g,%s_amplitude=%.8g\n", rate, a, candidateName, b);
    return a >= 0 && b >= 0 && std::abs(a - b) <= 2.e-6;
}

void measure(int rate, int frames, bool inPlace) {
    auto input = noise(64 * frames);
    Reference reference;
    Candidate candidate;
    Stereo output{std::vector<float>(frames), std::vector<float>(frames)};
    const ChainBoundaryResampler::BlockProcessFunc process = identity;
    auto run = [&](auto& boundary, int index) {
        const int start = (index % 64) * frames;
        float* src[] = {input[0].data() + start, input[1].data() + start};
        float* dst[] = {output[0].data(), output[1].data()};
        // Same input restoration on both sides. Include its cost in this row.
        if (inPlace)
            identity(src, dst, frames);
        if (!boundary.ProcessBlock(inPlace ? dst : src, dst, frames, process))
            std::abort();
        return dst[index & 1][frames - 1];
    };
    // The pinned implementation primes up to 70 frames at startup. Both
    // configurations leave enough room for that even at a 64-frame callback.
    const int prepared = inPlace ? 512 : maxBlock;
    const std::string name = rate == 48000 ? "bypass" : "stereo";
    bench::compare(casePrefix + name + (inPlace ? "/in-place" : "/separate"), frames, rate,
                   [&] { reference.Reset(rate, prepared); },
                   [&] { candidate.Reset(rate, prepared); },
                   [&](int i) { return run(reference, i); },
                   [&](int i) { return run(candidate, i); });
}
} // namespace

int main() {
    if (Candidate::supports(48001) || Candidate::supports(45024) ||
        Candidate::supports(44100.75))
        return 1;
    for (int rate : rates)
        if (!check(rate)) {
#ifdef T3K_COMPACT_CPP
            std::fprintf(stderr, "Compact C++ resampling check failed at %d Hz\n", rate);
#else
            std::fprintf(stderr, "Resampling check failed at %d Hz (trap %d)\n", rate, blood_last_trap_code());
#endif
            return 1;
        }
    for (int rate : {88200, 96000, 176400, 192000})
        if (!checkFold(rate))
            return 1;
    for (int rate : rates)
        for (int frames : {64, 128, 512})
            for (bool inPlace : {true, false})
                measure(rate, frames, inPlace);
}
