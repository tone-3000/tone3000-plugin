#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// Measure steady-state throughput and individual callback tails separately.
// Setup, reset, warm-up, statistics and I/O are all outside the timed regions.
namespace bench {
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::duration<double, std::nano>;

inline double percentile(std::vector<double> values, double p) {
    std::sort(values.begin(), values.end());
    const double index = (values.size() - 1) * p;
    const auto lo = static_cast<std::size_t>(index);
    const auto hi = static_cast<std::size_t>(std::ceil(index));
    return values[lo] + (values[hi] - values[lo]) * (index - lo);
}

struct Samples {
    std::vector<double> batches, callbacks;
    double sum = 0;
};

template<class ResetRef, class ResetCandidate, class RunRef, class RunCandidate>
void compare(const std::string& name, int frames, double rate,
             ResetRef resetRef, ResetCandidate resetCandidate,
             RunRef runRef, RunCandidate runCandidate, int warmFrames = 8192) {
    constexpr int pairs = 20;
    constexpr int blocks = 256;
    Samples ref, candidate;
    std::vector<double> ratios;
    for (auto* s : {&ref, &candidate}) {
        s->callbacks.reserve(pairs * blocks);
        s->batches.reserve(pairs);
    }
    const auto measure = [&](auto& reset, auto& run, Samples& s) {
        reset();
        double sum = 0;
        const int warm = std::max(32, (warmFrames + frames - 1) / frames);
        for (int i = 0; i < warm; ++i)
            sum += run(i);
        const auto start = Clock::now();
        for (int i = warm; i < warm + blocks; ++i)
            sum += run(i);
        const auto elapsed = Ns(Clock::now() - start).count();
        s.batches.push_back(elapsed / blocks);
        for (int i = warm + blocks; i < warm + 2 * blocks; ++i) {
            const auto t = Clock::now();
            sum += run(i);
            s.callbacks.push_back(Ns(Clock::now() - t).count());
        }
        if (!std::isfinite(sum) || elapsed <= 0) {
            std::fprintf(stderr, "Invalid benchmark for %s\n", name.c_str());
            std::exit(1);
        }
        s.sum += sum;
    };
    for (int pair = 0; pair < pairs; ++pair) {
        if (pair % 2 == 0) {
            measure(resetRef, runRef, ref);
            measure(resetCandidate, runCandidate, candidate);
        } else {
            measure(resetCandidate, runCandidate, candidate);
            measure(resetRef, runRef, ref);
        }
        ratios.push_back(ref.batches.back() / candidate.batches.back());
    }
    const auto a = percentile(ref.batches, .5);
    const auto b = percentile(candidate.batches, .5);
    std::printf("RESULT,%s,%.0f,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.4f,%.4f,%.4f,%.8g,%.8g\n",
                name.c_str(), rate, frames, a, b,
                percentile(ref.callbacks, .5), percentile(candidate.callbacks, .5),
                percentile(ref.callbacks, .99), percentile(candidate.callbacks, .99),
                percentile(ratios, .5), percentile(ratios, .1), percentile(ratios, .9),
                ref.sum, candidate.sum);
    std::fflush(stdout);
}
} // namespace bench
