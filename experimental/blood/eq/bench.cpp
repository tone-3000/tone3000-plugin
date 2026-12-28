#include "../benchmark.h"
#include "BloodEq.h"

#include <limits>
#include <numbers>
#include <random>
#include <type_traits>

namespace {
using Audio = juce::AudioBuffer<float>;
using Type = BlockEq::BandType;
using Band = BlockEq::Band;

void require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// Grow from one presence bell to the full strip in a fixed order.
template <class Eq>
void configure(Eq& eq, int count) {
  eq.setBand(3, {Type::Bell, 1650, 3.5f, 1.3f});
  if (count >= 2)
    eq.setBand(0, {Type::LowCut, 78, 0, 0.71f});
  if (count >= 3)
    eq.setBand(5, {Type::HighShelf, 8200, -4, 0.76f});
  if (count >= 4)
    eq.setBand(1, {Type::Bell, 245, -4.5f, 1.15f});
  if (count >= 5)
    eq.setBand(2, {Type::Bell, 630, 2, 0.8f});
  if (count == 6)
    eq.setBand(4, {Type::Bell, 3590, -3, 2.2f});
}

void verifyInvalidParameters() {
  const std::array<float, 5> sentinel{1, 2, 3, 4, 5};
  auto coeff = sentinel;
  const auto reject = [&](float hz, float gain, float q, double rate) {
    const int status = t3k_eq_design(coeff.data(), coeff.size(), static_cast<int>(Type::Bell),
                                     hz, gain, q, rate);
    require(status == 0 && coeff == sentinel, "Invalid parameters changed EQ coefficients");
  };
  constexpr auto infinity = std::numeric_limits<float>::infinity();
  for (float value : {std::numeric_limits<float>::quiet_NaN(), infinity, -infinity}) {
    reject(value, 3, 1, 48000);
    reject(440, value, 1, 48000);
    reject(440, 3, value, 48000);
    reject(440, 3, 1, value);
  }
}

void verifyRejectedEdit() {
  BloodEq eq, control;
  eq.prepare(48000);
  control.prepare(48000);
  configure(eq, 1);
  configure(control, 1);
  const auto compare = [&] {
    // The next block starts with the tail of these impulses. A rejection
    // must preserve both channels' history as well as the coefficients.
    Audio a(2, 128);
    a.clear();
    a.setSample(0, 127, 1.0f);
    a.setSample(1, 126, -0.5f);
    Audio b(a);
    require(eq.isActive() && eq.process(a) && control.process(b), "Processing failed after a rejected edit");
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < a.getNumSamples(); ++i)
        require(a.getSample(c, i) == b.getSample(c, i), "Rejected edit changed the last valid EQ state");
  };
  compare();
  bool rejected = false;
  try {
    eq.setBand(3, {Type::Bell, 1650, std::numeric_limits<float>::quiet_NaN(), 1.3f});
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  require(rejected, "Non-finite gain was accepted");
  compare();
  eq.prepare(96000);
  control.prepare(96000);
  compare();
  rejected = false;
  try {
    eq.prepare(std::numeric_limits<double>::infinity());
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  require(rejected, "Infinite sample rate was accepted");
  compare();
  configure(eq, 1);
  configure(control, 1);
  compare();
}

void verify(double rate) {
  BlockEq reference;
  BloodEq candidate;
  reference.prepare(rate);
  candidate.prepare(rate);
  std::mt19937 rng(23);
  float maxError = 0;
  double energy = 0, error = 0;
  int phase = 0;
  const auto compare = [&](int channels, int n) {
    require(reference.isActive() == candidate.isActive(), "EQ activity differs");
    Audio a(channels, n);
    for (int ch = 0; ch < channels; ++ch) {
      auto* out = a.getWritePointer(ch);
      for (int i = 0; i < n; ++i) {
        const double t = 2 * std::numbers::pi * (phase + i) / rate;
        const double noise = rng() / 2147483648.0 - 1;
        out[i] = static_cast<float>(0.06 * noise + 0.08 * std::sin((ch ? 7350 : 250) * t) +
                                    0.04 * std::sin((ch ? 92 : 1650) * t));
      }
    }
    phase += n;
    Audio b(a);
    if (reference.isActive())
      reference.process(a);
    if (candidate.isActive())
      require(candidate.process(b), "Blood EQ processing failed");
    for (int ch = 0; ch < channels; ++ch) {
      for (int i = 0; i < n; ++i) {
        const float x = a.getSample(ch, i), y = b.getSample(ch, i);
        require(std::isfinite(x) && std::isfinite(y), "Non-finite EQ sample");
        maxError = std::max(maxError, std::abs(x - y));
        error += double(x - y) * (x - y);
        energy += double(x) * x;
      }
    }
  };
  const auto both = [&](auto change) {
    change(reference);
    change(candidate);
    compare(2, 257);
    compare(1, 63);
    compare(2, 1);
    compare(2, 512);
  };

  compare(2, 128); // Flat skip.
  both([](auto& eq) { eq.setBand(1, Band{Type::Bell, 250, 0.049f, 2}); });
  both([](auto& eq) { eq.setBand(1, Band{Type::Bell, 250, 0.05f, 2}); });
  both([](auto& eq) { eq.setBand(1, Band{Type::Bell, 250, 0, 2}); });
  for (int count = 1; count <= BlockEq::kNumBands; ++count)
    both([&](auto& eq) { configure(eq, count); });
  both([](auto& eq) { eq.setBand(0, Band{Type::LowShelf, 95, 4, 0.8f}); });
  both([](auto& eq) { eq.setBand(5, Band{Type::HighCut, 11350, 0, 0.9f}); });
  both([](auto& eq) { eq.setBand(3, Band{Type::Bell, 1650, 0, 1}); });
  both([](auto& eq) { eq.setBand(4, Band{Type::HighShelf, 21500, -17, 0.02f}); });
  both([](auto& eq) { eq.setEnabled(false); });
  both([](auto& eq) { eq.setEnabled(true); });
  both([](auto& eq) { eq.setPre(true); });
  both([&](auto& eq) { eq.prepare(rate); });
  both([](auto& eq) { eq.resetToDefault(); });
  for (int i = 0; i < 32; ++i) {
    const Band b{Type::Bell, 180.0f + i * 120, i % 2 ? -4.5f : 5.0f, 0.3f + i * 0.2f};
    reference.setBand(2, b);
    candidate.setBand(2, b);
    compare(2, 127);
  }
  const auto relative = std::sqrt(error / energy);
  std::printf("CHECK,eq,%.0f,max_error=%.9g,relative_rms=%.9g\n", rate, maxError, relative);
  require(maxError <= 1e-5f && relative <= 1e-5, "EQ exceeds the sample tolerance");
}

void measure(int channels, int bands, int frames) {
  constexpr double rate = 48000;
  BlockEq reference;
  BloodEq candidate;
  configure(reference, bands);
  configure(candidate, bands);

  // The DSP is in place. Restore a fresh input for every timed callback
  // outside the timing window, including warm-up and both measurement passes.
  std::mt19937 rng(42);
  std::vector<Audio> source, blocks;
  for (int i = 0; i < 32; ++i) {
    auto& block = source.emplace_back(channels, frames);
    for (int ch = 0; ch < channels; ++ch)
      for (int j = 0; j < frames; ++j)
        block.setSample(ch, j, static_cast<float>(rng()) / 8589934592.0f - 0.25f);
  }
  blocks.resize(1024);
  const auto reset = [&](auto& eq) {
    eq.prepare(rate);
    for (size_t i = 0; i < blocks.size(); ++i)
      blocks[i].makeCopyOf(source[i % source.size()], true);
  };
  const auto run = [&](auto& eq, int block) {
    auto& audio = blocks.at(static_cast<size_t>(block));
    if (eq.isActive()) {
      if constexpr (std::is_same_v<decltype(eq), BloodEq&>)
        require(eq.process(audio), "Blood EQ processing failed");
      else
        eq.process(audio);
    }
    return audio.getSample(0, frames - 1) + audio.getSample(channels - 1, frames - 1);
  };
  const auto name = std::string(channels == 1 ? "eq/mono/" : "eq/stereo/") +
                    std::to_string(bands) + "-band";
  bench::compare(name, frames, rate, [&] { reset(reference); }, [&] { reset(candidate); },
                 [&](int i) { return run(reference, i); },
                 [&](int i) { return run(candidate, i); });
}
} // namespace

int main() try {
  verifyInvalidParameters();
  verifyRejectedEdit();
  for (double rate : {44100., 48000., 96000., 192000., 384000.})
    verify(rate);
  std::printf("RESOURCE,eq,cpp_object_bytes=%zu,blood_object_bytes=%zu\n",
              sizeof(BlockEq), sizeof(BloodEq));
  for (int channels : {1, 2})
    for (int bands = 1; bands <= BlockEq::kNumBands; ++bands)
      for (int frames : {32, 64, 128, 512})
        measure(channels, bands, frames);
  return 0;
} catch (const std::exception& e) {
  std::fprintf(stderr, "EQ failed: %s\n", e.what());
  return 1;
}
