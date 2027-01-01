#pragma once

// Experimental adapter for the AudioDSPTools ProcessBlock contract.
// See NOTICE for the original sources and licenses.
#include "resampling_ffi.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace resampling {
class BloodBoundary {
public:
    using BlockProcessFunc = std::function<void(float**, float**, int)>;

    static bool supports(double rate) {
        // Only advertise configurations checked against the pinned boundary.
        // Leave arbitrary host rates to the existing converter.
        return rate == 44100 || rate == 48000 || rate == 88200 ||
               rate == 96000 || rate == 176400 || rate == 192000;
    }

    // As in the original, re-preparing the same stream clears audio but
    // preserves fractional timing. A new configuration starts with silence.
    void Reset(double sampleRate, int maxBlockSize) {
        if (!supports(sampleRate) || maxBlockSize < 1 || maxBlockSize > 8192)
            throw std::invalid_argument("Unsupported sample rate or maximum block size");
        const int rate = static_cast<int>(sampleRate);
        if (rate == hostRate && maxBlockSize == maxFrames) {
            input.clearHistory();
            output.clearHistory();
            return;
        }
        if (rate == baseRate) {
            *this = BloodBoundary{};
            hostRate = rate;
            maxFrames = maxBlockSize;
            return;
        }

        hostRate = 0;
        const int gcd = std::gcd(rate, baseRate);
        const int host = rate / gcd;
        const int chain = baseRate / gcd;
        // The reference primes the return converter with enough silent
        // samples for one output. Seed both lags after those silent pops.
        const int middle = 14 + chain / host;
        prefill = 14 + middle * host / chain;
        input.prepare(host, chain, prefill * chain - middle * host);
        output.prepare(chain, host, middle * host);

        // A partial callback from the previous block can contribute extra
        // frames. The callback itself is still capped per host block.
        const int room = callbackLimit(maxBlockSize, rate) + 2;
        for (auto& channel : converted)
            channel.resize(room);
        for (auto& channel : processed)
            channel.resize(room);
        hostRate = rate;
        maxFrames = maxBlockSize;
    }

    // Warm-up only. The processor measures the actual delay with an impulse.
    int GetLatency() const { return prefill; }

    std::size_t instanceBytes() const {
        std::size_t bytes = sizeof(*this);
        for (auto* pass : {&input, &output}) {
            if (pass->state)
                bytes += sizeof(*pass->state);
            bytes += pass->taps.capacity() * sizeof(float);
        }
        for (int c = 0; c < 2; ++c)
            bytes += (converted[c].capacity() + processed[c].capacity()) * sizeof(float);
        return bytes;
    }

    bool ProcessBlock(float** in, float** out, int frames, BlockProcessFunc process) {
        if (frames < 0 || frames > maxFrames || !hostRate)
            return false;
        if (frames == 0)
            return true;
        if (hostRate == baseRate) {
            process(in, out, frames);
            return true;
        }
        const int limit = callbackLimit(frames, hostRate);
        float* midIn[] = {converted[0].data(), converted[1].data()};
        float* midOut[] = {processed[0].data(), processed[1].data()};
        const int count = input.run(in, frames, midIn, converted[0].size(), limit);
        if (count < 0)
            return false;
        for (int i = 0; i < count; i += limit) {
            float* src[] = {midIn[0] + i, midIn[1] + i};
            float* dst[] = {midOut[0] + i, midOut[1] + i};
            process(src, dst, std::min(count - i, limit));
        }
        return output.run(midOut, count, out, frames, 0) == frames;
    }

private:
    static constexpr int baseRate = 48000;
    int hostRate = 0, maxFrames = 0, prefill = 0;

    static int callbackLimit(int frames, int rate) {
        // Keep the reference's order of operations at exact multiples.
        return static_cast<int>(std::ceil(frames / (static_cast<double>(rate) / baseRate)));
    }

    struct Pass {
        std::unique_ptr<resampling_ResampleState> state;
        std::vector<float> taps;
        int step = 0, denominator = 0;

        void clearHistory() {
            if (state) {
                std::fill_n(state->left, 32, 0.f);
                std::fill_n(state->right, 32, 0.f);
            }
        }

        void prepare(int from, int to, int lag) {
            step = from;
            denominator = to;
            state = std::make_unique<resampling_ResampleState>();
            state->lag = lag;
            taps.resize(24 * to);
            if (!t3k_resample_plan(taps.data(), taps.size(), to))
                throw std::runtime_error("Blood Lanczos plan failed");
        }

        int run(float** in, int n, float** out, std::size_t capacity, int chunk) {
            const auto code = t3k_resample(state.get(), taps.data(), taps.size(), step, denominator,
                                           in[0], n, in[1], n, out[0], capacity, out[1], capacity, chunk);
            return static_cast<int>(code) - 1;
        }
    };

    Pass input, output;
    std::vector<float> converted[2], processed[2];
};
} // namespace resampling
