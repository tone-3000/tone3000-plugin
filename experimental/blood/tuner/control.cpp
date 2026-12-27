#include <algorithm>
#include <cstddef>

// Zero padding lets the last partial group use the same fixed-width loop.
size_t cpp_yin(const float* src, size_t n, float* dst, size_t count,
               size_t lo, size_t hi, double threshold) {
    if (!src || !dst || n != 2048 || hi >= 1024 || count <= hi || lo < 2 || lo > hi)
        return 0;
    double samples[2080]{};
    for (size_t i = 0; i < n; ++i) samples[i] = src[i];
    dst[0] = 1.0f;
    double total = 0;
    size_t best = 0;
    for (size_t first = 1; first <= hi; first += 32) {
        double diff[32]{};
        for (size_t i = 0; i < n - hi; ++i) {
            for (size_t j = 0; j < 32; ++j) {
                const double delta = samples[i] - samples[i + first + j];
                diff[j] += delta * delta;
            }
        }
        for (size_t lag = first; lag <= std::min(first + 31, hi); ++lag) {
            const double value = diff[lag - first];
            total += value;
            const float y = total > 0.0 ? static_cast<float>(value * lag / total) : 1.0f;
            dst[lag] = y;
            if (lag < lo) continue;
            if (lag > lo && dst[lag - 1] < threshold && y >= dst[lag - 1]) return lag - 1;
            if (y < dst[best]) best = lag;
        }
    }
    if (dst[hi] < threshold) return hi;
    return dst[best] <= 0.3f ? best : 1;
}
