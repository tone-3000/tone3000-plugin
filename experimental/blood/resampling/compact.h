#pragma once

// Modified stereo Lanczos boundary for the AudioDSPTools ProcessBlock contract.
// See NOTICE for the original sources and licenses.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || defined(__AVX__)
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#elif defined(_M_ARM64)
#include <arm64_neon.h>
#endif

namespace resampling {
class CompactBoundary {
public:
    using BlockProcessFunc = std::function<void(float**, float**, int)>;

    static bool supports(double rate) {
        return rate == 44100 || rate == 48000 || rate == 88200 ||
               rate == 96000 || rate == 176400 || rate == 192000;
    }

    void Reset(double sampleRate, int maxBlockSize) {
        if (!supports(sampleRate) || maxBlockSize < 1 || maxBlockSize > 8192)
            throw std::invalid_argument("Unsupported sample rate or maximum block size");
        const int rate = static_cast<int>(sampleRate);
        if (rate == hostRate && maxBlockSize == maxFrames) {
            // Re-preparing the same stream clears audio but retains its clock.
            if (rate != baseRate) {
                input.clearHistory();
                output.clearHistory();
            }
            return;
        }

        CompactBoundary next;
        next.hostRate = rate;
        next.maxFrames = maxBlockSize;
        if (rate != baseRate) {
            const int divisor = std::gcd(rate, baseRate);
            const int host = rate / divisor, chain = baseRate / divisor;
            const int middle = 14 + chain / host;
            next.prefill = 14 + middle * host / chain;
            const int room = next.callbackLimit(maxBlockSize) + 2;
            next.input.prepare(host, chain, next.prefill * chain - middle * host, maxBlockSize);
            next.output.prepare(chain, host, middle * host, room);
            for (auto& ch : next.converted)
                ch.resize(room);
        }
        *this = std::move(next);
    }

    int GetLatency() const { return prefill; }

    std::size_t instanceBytes() const {
        std::size_t bytes = sizeof(*this);
        for (const auto* pass : {&input, &output}) {
            bytes += pass->taps.capacity() * sizeof(Row);
            for (const auto& ch : pass->samples)
                bytes += ch.capacity() * sizeof(float);
        }
        for (const auto& ch : converted)
            bytes += ch.capacity() * sizeof(float);
        return bytes;
    }

    bool ProcessBlock(float** in, float** out, int frames, BlockProcessFunc process) {
        if (!hostRate || frames < 0 || frames > maxFrames)
            return false;
        if (!frames)
            return true;
        if (hostRate == baseRate) {
            process(in, out, frames);
            return true;
        }

        const int limit = callbackLimit(frames);
        // A new chunk starts only when more than one sample is available.
        int available = input.lag + frames * input.den - 13 * input.den;
        int count = 0;
        while (available > input.step) {
            const int n = std::min(limit, (available + input.step - 1) / input.step);
            count += n;
            available -= n * input.step;
        }
        if (count > static_cast<int>(converted[0].size()) ||
            output.lag + count * output.den <= 13 * output.den + (frames - 1) * output.step)
            return false;

        for (int c = 0; c < 2; ++c)
            std::memcpy(input.data(c), in[c], frames * sizeof(float));
        float* mid[] = {converted[0].data(), converted[1].data()};
        input.run(frames, mid, count);
        for (int i = 0; i < count; i += limit) {
            float* src[] = {mid[0] + i, mid[1] + i};
            // Write directly behind the return converter's history.
            float* dst[] = {output.data(0) + i, output.data(1) + i};
            process(src, dst, std::min(count - i, limit));
        }
        output.run(count, out, frames);
        return true;
    }

private:
    static constexpr int baseRate = 48000;
    int hostRate = 0, maxFrames = 0, prefill = 0;

    int callbackLimit(int frames) const {
        return static_cast<int>(std::ceil(frames / (static_cast<double>(hostRate) / baseRate)));
    }

    struct alignas(32) Row {
        float tap[24];
    };

    static float lanczos(double x) {
        if (std::abs(x) < 1.e-7)
            return 1.f;
        const double a = std::numbers::pi * x;
        return static_cast<float>(12.0 * std::sin(a) * std::sin(a / 12.0) / (a * a));
    }

    static float filter(const float* x, const float* t) {
#if defined(__AVX__)
        const auto a = _mm256_mul_ps(_mm256_loadu_ps(x), _mm256_load_ps(t));
        const auto b = _mm256_mul_ps(_mm256_loadu_ps(x + 8), _mm256_load_ps(t + 8));
        const auto c = _mm256_mul_ps(_mm256_loadu_ps(x + 16), _mm256_load_ps(t + 16));
        const auto v = _mm256_add_ps(_mm256_add_ps(a, b), c);
        const auto sum = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
#elif defined(__SSE2__) || defined(_M_X64)
        const auto mul = [&](int i) { return _mm_mul_ps(_mm_loadu_ps(x + i), _mm_load_ps(t + i)); };
        const auto a = _mm_add_ps(mul(0), mul(4));
        const auto b = _mm_add_ps(mul(8), mul(12));
        const auto c = _mm_add_ps(mul(16), mul(20));
        const auto sum = _mm_add_ps(_mm_add_ps(a, b), c);
#elif defined(__aarch64__) || defined(_M_ARM64)
        auto a = vmulq_f32(vld1q_f32(x), vld1q_f32(t));
        auto b = vmulq_f32(vld1q_f32(x + 4), vld1q_f32(t + 4));
        a = vfmaq_f32(a, vld1q_f32(x + 8), vld1q_f32(t + 8));
        b = vfmaq_f32(b, vld1q_f32(x + 12), vld1q_f32(t + 12));
        a = vfmaq_f32(a, vld1q_f32(x + 16), vld1q_f32(t + 16));
        b = vfmaq_f32(b, vld1q_f32(x + 20), vld1q_f32(t + 20));
        return vaddvq_f32(vaddq_f32(a, b));
#else
        float result = 0;
        for (int i = 0; i < 24; ++i)
            result += x[i] * t[i];
        return result;
#endif
#if defined(__SSE2__) || defined(_M_X64) || defined(__AVX__)
        const auto pair = _mm_add_ps(sum, _mm_movehl_ps(sum, sum));
        return _mm_cvtss_f32(_mm_add_ss(pair, _mm_shuffle_ps(pair, pair, 0x55)));
#endif
    }

    struct Pass {
        static constexpr int history = 32;
        int step = 0, den = 0, lag = 0;
        std::vector<Row> taps;
        std::vector<float> samples[2];

        float* data(int channel) { return samples[channel].data() + history; }

        void clearHistory() {
            for (auto& ch : samples)
                std::fill_n(ch.data(), history, 0.f);
        }

        void prepare(int from, int to, int initialLag, int frames) {
            step = from;
            den = to;
            lag = initialLag;
            for (auto& ch : samples)
                ch.resize(history + frames);
            taps.resize(den);
            for (int p = 0; p < den; ++p) {
                const double row = 8192.0 * (1.0 - static_cast<double>(p) / den);
                const double blend = row - std::floor(row);
                for (int i = 0; i < 24; ++i) {
                    const double x = std::floor(row) / 8192.0 + i - 12.0;
                    const float a = lanczos(x), b = lanczos(x + 1.0 / 8192.0);
                    taps[p].tap[i] = static_cast<float>(a + (b - a) * blend);
                }
            }
        }

        void run(int frames, float** out, int count) {
            // The first window starts 12 samples before the fractional center.
            const int start = (history - 12) * den - lag;
            int pos = start / den, phase = start % den;
            const int stride = step / den, increment = step % den;
            const auto* l = samples[0].data();
            const auto* r = samples[1].data();
            for (int i = 0; i < count; ++i) {
                // Retain the reference's finite-precision taps even at phase zero.
                // The processor measures latency from the resulting impulse peak.
                const float* t = taps[phase].tap;
                out[0][i] = filter(l + pos, t);
                out[1][i] = filter(r + pos, t);
                phase += increment;
                const int carry = phase >= den;
                pos += stride + carry;
                phase -= carry * den;
            }
            lag += frames * den - count * step;
            for (auto& ch : samples)
                std::memmove(ch.data(), ch.data() + frames, history * sizeof(float));
        }
    };

    Pass input, output;
    std::vector<float> converted[2];
};
} // namespace resampling
