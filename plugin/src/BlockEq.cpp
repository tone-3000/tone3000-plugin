#include "BlockEq.h"
#include <cmath>
#if defined(_M_X64) && !defined(__clang__)
#include <xmmintrin.h>
#endif

namespace {

// The channels a pass runs on. A Sample carries one value per channel, and the
// filter arithmetic in Stage is written once for both.
struct MonoLane {
  using Sample = float;
  static forcedinline Sample broadcast(float v) { return v; }
  static forcedinline Sample load(const float* left, const float*) { return *left; }
  static forcedinline void store(Sample v, float* left, float*) { *left = v; }
};

#if defined(__GNUC__) || defined(__clang__)
// Use the compiler's vector type so both paths can share the same expressions.
struct StereoLanes {
  using Sample = float __attribute__((vector_size(16)));
  static forcedinline Sample broadcast(float v) { return Sample{v, v, v, v}; }
  static forcedinline Sample load(const float* left, const float* right) {
    return Sample{*left, *right, 0.0f, 0.0f};
  }
  static forcedinline void store(Sample v, float* left, float* right) {
    *left = v[0];
    *right = v[1];
  }
};
#elif defined(_M_X64)
// MSVC has no built-in vector type with operators, so wrap SSE.
struct StereoLanes {
  struct Sample {
    __m128 v;
    friend forcedinline Sample operator+(Sample a, Sample b) { return {_mm_add_ps(a.v, b.v)}; }
    friend forcedinline Sample operator-(Sample a, Sample b) { return {_mm_sub_ps(a.v, b.v)}; }
    friend forcedinline Sample operator*(Sample a, Sample b) { return {_mm_mul_ps(a.v, b.v)}; }
  };
  static forcedinline Sample broadcast(float v) { return {_mm_set1_ps(v)}; }
  static forcedinline Sample load(const float* left, const float* right) {
    return {_mm_unpacklo_ps(_mm_load_ss(left), _mm_load_ss(right))};
  }
  static forcedinline void store(Sample s, float* left, float* right) {
    _mm_store_ss(left, s.v);
    _mm_store_ss(right, _mm_shuffle_ps(s.v, s.v, _MM_SHUFFLE(1, 1, 1, 1)));
  }
};
#else
// Anything else, such as MSVC on arm64: the same arithmetic on a plain pair.
struct StereoLanes {
  struct Sample {
    float l, r;
    friend forcedinline Sample operator+(Sample a, Sample b) { return {a.l + b.l, a.r + b.r}; }
    friend forcedinline Sample operator-(Sample a, Sample b) { return {a.l - b.l, a.r - b.r}; }
    friend forcedinline Sample operator*(Sample a, Sample b) { return {a.l * b.l, a.r * b.r}; }
  };
  static forcedinline Sample broadcast(float v) { return {v, v}; }
  static forcedinline Sample load(const float* left, const float* right) { return {*left, *right}; }
  static forcedinline void store(Sample s, float* left, float* right) {
    *left = s.l;
    *right = s.r;
  }
};
#endif

// One band's coefficients and delay state, held in locals for a whole pass so
// the sample loop keeps them in registers.
template <typename Lanes>
struct Stage {
  using Sample = typename Lanes::Sample;
  Sample b0, b1, b2, a1, a2, z1, z2;

  template <typename Biquad>
  explicit forcedinline Stage(const Biquad& f)
      : b0(Lanes::broadcast(f.b0)),
        b1(Lanes::broadcast(f.b1)),
        b2(Lanes::broadcast(f.b2)),
        a1(Lanes::broadcast(f.a1)),
        a2(Lanes::broadcast(f.a2)),
        z1(Lanes::load(&f.z1[0], &f.z1[1])),
        z2(Lanes::load(&f.z2[0], &f.z2[1])) {}

  static forcedinline Sample feedback(Sample product) noexcept {
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
    // GCC can fuse the feedback multiply into the vector subtraction on
    // Arm. The original scalar loop rounds that product first.
    return __builtin_assoc_barrier(product);
#else
    return product;
#endif
  }

  forcedinline Sample tick(Sample x) noexcept {
    const Sample y = b0 * x + z1;
    z1 = b1 * x - feedback(a1 * y) + z2;
    z2 = b2 * x - feedback(a2 * y);
    return y;
  }

  template <typename Biquad>
  forcedinline void saveState(Biquad& f) const {
    Lanes::store(z1, &f.z1[0], &f.z1[1]);
    Lanes::store(z2, &f.z2[0], &f.z2[1]);
  }
};

// Runs 1 to 3 consecutive bands in one pass over the block. Each band waits on
// its own previous sample, so the CPU can overlap bands that share a pass.
// Groups of three limit register pressure on x86-64.
template <typename Lanes, int kStages, typename Biquad>
void processPass(Biquad* const* f, float* left, float* right, int numSamples) {
  static_assert(kStages >= 1 && kStages <= 3);
  Stage<Lanes> first(*f[0]), second(*f[kStages > 1 ? 1 : 0]), third(*f[kStages > 2 ? 2 : 0]);
  for (int i = 0; i < numSamples; ++i) {
    auto x = first.tick(Lanes::load(left + i, right + i));
    if constexpr (kStages > 1)
      x = second.tick(x);
    if constexpr (kStages > 2)
      x = third.tick(x);
    Lanes::store(x, left + i, right + i);
  }
  first.saveState(*f[0]);
  if constexpr (kStages > 1)
    second.saveState(*f[1]);
  if constexpr (kStages > 2)
    third.saveState(*f[2]);
}

template <typename Lanes, typename Biquad>
void processCascade(Biquad* const* f, int count, float* left, float* right, int numSamples) {
  for (; count >= 3; f += 3, count -= 3)
    processPass<Lanes, 3>(f, left, right, numSamples);
  if (count == 2)
    processPass<Lanes, 2>(f, left, right, numSamples);
  else if (count == 1)
    processPass<Lanes, 1>(f, left, right, numSamples);
}

}  // namespace

std::array<BlockEq::Band, BlockEq::kNumBands> BlockEq::defaultBands() {
  return {{
      {BandType::LowShelf, 100.0f, 0.0f, 0.71f},
      {BandType::Bell, 250.0f, 0.0f, 1.0f},
      {BandType::Bell, 650.0f, 0.0f, 1.0f},
      {BandType::Bell, 1600.0f, 0.0f, 1.0f},
      {BandType::Bell, 3500.0f, 0.0f, 1.4f},
      {BandType::HighShelf, 8000.0f, 0.0f, 0.71f},
  }};
}

BlockEq::BandType BlockEq::coerceTypeForBand(int index, BandType type) {
  if (index == 0)
    return (type == BandType::LowCut || type == BandType::LowShelf) ? type : BandType::LowShelf;
  if (index == kNumBands - 1)
    return (type == BandType::HighCut || type == BandType::HighShelf) ? type : BandType::HighShelf;
  return BandType::Bell;
}

BlockEq::BlockEq() : bands(defaultBands()) {
  updateActivity();
}

void BlockEq::prepare(double newSampleRate) {
  sampleRate = newSampleRate > 0.0 ? newSampleRate : 48000.0;
  for (int i = 0; i < kNumBands; ++i) {
    updateBand(i);
    filters[static_cast<size_t>(i)].resetState();
  }
  updateActivity();
}

bool BlockEq::setBand(int index, const Band& band) {
  if (index < 0 || index >= kNumBands)
    return false;
  Band clamped = clampBand(band);
  clamped.type = coerceTypeForBand(index, clamped.type);
  bands[static_cast<size_t>(index)] = clamped;
  updateBand(index);

  const bool wasActive = anyBandActive;
  updateActivity();
  // Coming back from the flat-skip path: filter state is stale, clear it so
  // the first processed block doesn't ring with old history.
  if (!wasActive && anyBandActive)
    for (auto& f : filters)
      f.resetState();
  return true;
}

bool BlockEq::setBandFromVar(int index, const juce::var& bandVar) {
  if (!bandVar.isObject())
    return false;
  Band band;
  band.type = bandTypeFromString(bandVar.getProperty("type", "bell").toString());
  band.freqHz = static_cast<float>(static_cast<double>(bandVar.getProperty("freqHz", 1000.0)));
  band.gainDb = static_cast<float>(static_cast<double>(bandVar.getProperty("gainDb", 0.0)));
  band.q = static_cast<float>(static_cast<double>(bandVar.getProperty("q", 1.0)));
  return setBand(index, band);
}

void BlockEq::resetToDefault() {
  bands = defaultBands();
  enabled = true;
  pre = false;
  for (int i = 0; i < kNumBands; ++i) {
    updateBand(i);
    filters[static_cast<size_t>(i)].resetState();
  }
  updateActivity();
}

void BlockEq::setEnabled(bool shouldBeEnabled) {
  // Re-engaging after a bypass: filter state is stale, clear it so the first
  // processed block doesn't ring with old history.
  if (!enabled && shouldBeEnabled)
    for (auto& f : filters)
      f.resetState();
  enabled = shouldBeEnabled;
}

void BlockEq::setPre(bool shouldBePre) {
  // Moving position mid-signal: the filters hold history from the other tap
  // point, clear it so the first processed block doesn't ring.
  if (pre != shouldBePre)
    for (auto& f : filters)
      f.resetState();
  pre = shouldBePre;
}

void BlockEq::process(juce::AudioBuffer<float>& buffer) {
  const int numSamples = buffer.getNumSamples();
  const int numChannels = juce::jmin(buffer.getNumChannels(), 2);

  std::array<Biquad*, kNumBands> active{};
  int numActive = 0;
  for (size_t b = 0; b < filters.size(); ++b)
    if (bandActive[b])
      active[static_cast<size_t>(numActive++)] = &filters[b];
  if (numActive == 0 || numChannels == 0)
    return;

  float* left = buffer.getWritePointer(0);
  if (numChannels == 2)
    processCascade<StereoLanes>(active.data(), numActive, left, buffer.getWritePointer(1),
                                numSamples);
  else  // Mono never touches the right pointer.
    processCascade<MonoLane>(active.data(), numActive, left, left, numSamples);
}

bool BlockEq::isBandActive(const Band& band) {
  switch (band.type) {
    case BandType::Bell:
    case BandType::LowShelf:
    case BandType::HighShelf:
      return std::abs(band.gainDb) >= 0.05f;
    // Cuts shape the signal regardless of gain.
    case BandType::LowCut:
    case BandType::HighCut:
      return true;
  }
  return false;
}

BlockEq::Band BlockEq::clampBand(Band band) {
  band.freqHz = juce::jlimit(kMinFreqHz, kMaxFreqHz, band.freqHz);
  band.gainDb = juce::jlimit(-kMaxAbsGainDb, kMaxAbsGainDb, band.gainDb);
  band.q = juce::jlimit(kMinQ, kMaxQ, band.q);
  return band;
}

// RBJ Audio EQ Cookbook coefficients, A = 10^(dB/40). Keep in exact sync with
// the editor's mirror in plugin/ui/core/EqMath.cpp.
void BlockEq::updateBand(int index) {
  const Band& band = bands[static_cast<size_t>(index)];
  Biquad& f = filters[static_cast<size_t>(index)];
  bandActive[static_cast<size_t>(index)] = isBandActive(band);

  const double freq = juce::jlimit(static_cast<double>(kMinFreqHz),
                                   juce::jmin(static_cast<double>(kMaxFreqHz), sampleRate * 0.49),
                                   static_cast<double>(band.freqHz));
  const double A = std::pow(10.0, band.gainDb / 40.0);
  const double omega = 2.0 * juce::MathConstants<double>::pi * freq / sampleRate;
  const double sn = std::sin(omega);
  const double cs = std::cos(omega);
  const double alpha = sn / (2.0 * band.q);
  const double sqrtA = std::sqrt(A);

  double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;

  switch (band.type) {
    case BandType::LowCut:  // highpass
      b0 = (1.0 + cs) * 0.5;
      b1 = -(1.0 + cs);
      b2 = (1.0 + cs) * 0.5;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cs;
      a2 = 1.0 - alpha;
      break;
    case BandType::HighCut:  // lowpass
      b0 = (1.0 - cs) * 0.5;
      b1 = 1.0 - cs;
      b2 = (1.0 - cs) * 0.5;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cs;
      a2 = 1.0 - alpha;
      break;
    case BandType::Bell:
      b0 = 1.0 + alpha * A;
      b1 = -2.0 * cs;
      b2 = 1.0 - alpha * A;
      a0 = 1.0 + alpha / A;
      a1 = -2.0 * cs;
      a2 = 1.0 - alpha / A;
      break;
    case BandType::LowShelf:
      b0 = A * ((A + 1.0) - (A - 1.0) * cs + 2.0 * sqrtA * alpha);
      b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cs);
      b2 = A * ((A + 1.0) - (A - 1.0) * cs - 2.0 * sqrtA * alpha);
      a0 = (A + 1.0) + (A - 1.0) * cs + 2.0 * sqrtA * alpha;
      a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cs);
      a2 = (A + 1.0) + (A - 1.0) * cs - 2.0 * sqrtA * alpha;
      break;
    case BandType::HighShelf:
      b0 = A * ((A + 1.0) + (A - 1.0) * cs + 2.0 * sqrtA * alpha);
      b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cs);
      b2 = A * ((A + 1.0) + (A - 1.0) * cs - 2.0 * sqrtA * alpha);
      a0 = (A + 1.0) - (A - 1.0) * cs + 2.0 * sqrtA * alpha;
      a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cs);
      a2 = (A + 1.0) - (A - 1.0) * cs - 2.0 * sqrtA * alpha;
      break;
  }

  const double norm = 1.0 / a0;
  f.b0 = static_cast<float>(b0 * norm);
  f.b1 = static_cast<float>(b1 * norm);
  f.b2 = static_cast<float>(b2 * norm);
  f.a1 = static_cast<float>(a1 * norm);
  f.a2 = static_cast<float>(a2 * norm);
}

void BlockEq::updateActivity() {
  anyBandActive = false;
  for (bool active : bandActive)
    anyBandActive = anyBandActive || active;
}

juce::var BlockEq::toVar() const {
  juce::Array<juce::var> bandArray;
  for (const auto& band : bands) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("type", bandTypeToString(band.type));
    obj->setProperty("freqHz", static_cast<double>(band.freqHz));
    obj->setProperty("gainDb", static_cast<double>(band.gainDb));
    obj->setProperty("q", static_cast<double>(band.q));
    bandArray.add(juce::var(obj));
  }
  auto* eq = new juce::DynamicObject();
  eq->setProperty("enabled", enabled);
  eq->setProperty("pre", pre);
  eq->setProperty("bands", bandArray);
  return juce::var(eq);
}

juce::ValueTree BlockEq::toValueTree() const {
  juce::ValueTree tree("Eq");
  tree.setProperty("enabled", enabled, nullptr);
  tree.setProperty("pre", pre, nullptr);
  for (const auto& band : bands) {
    juce::ValueTree bandTree("Band");
    bandTree.setProperty("type", bandTypeToString(band.type), nullptr);
    bandTree.setProperty("freqHz", static_cast<double>(band.freqHz), nullptr);
    bandTree.setProperty("gainDb", static_cast<double>(band.gainDb), nullptr);
    bandTree.setProperty("q", static_cast<double>(band.q), nullptr);
    tree.appendChild(bandTree, nullptr);
  }
  return tree;
}

void BlockEq::restoreFromValueTree(const juce::ValueTree& tree) {
  bands = defaultBands();
  enabled = true;
  pre = false;
  if (tree.isValid() && tree.hasType("Eq")) {
    enabled = static_cast<bool>(tree.getProperty("enabled", true));
    pre = static_cast<bool>(tree.getProperty("pre", false));
    const int count = juce::jmin(tree.getNumChildren(), kNumBands);
    for (int i = 0; i < count; ++i) {
      const auto bandTree = tree.getChild(i);
      Band band;
      band.type = coerceTypeForBand(
          i, bandTypeFromString(bandTree.getProperty("type", "bell").toString()));
      band.freqHz = static_cast<float>(static_cast<double>(bandTree.getProperty("freqHz", 1000.0)));
      band.gainDb = static_cast<float>(static_cast<double>(bandTree.getProperty("gainDb", 0.0)));
      band.q = static_cast<float>(static_cast<double>(bandTree.getProperty("q", 1.0)));
      bands[static_cast<size_t>(i)] = clampBand(band);
    }
  }
  for (int i = 0; i < kNumBands; ++i) {
    updateBand(i);
    filters[static_cast<size_t>(i)].resetState();
  }
  updateActivity();
}

juce::String BlockEq::bandTypeToString(BandType type) {
  switch (type) {
    case BandType::LowCut: return "lowcut";
    case BandType::LowShelf: return "lowshelf";
    case BandType::Bell: return "bell";
    case BandType::HighShelf: return "highshelf";
    case BandType::HighCut: return "highcut";
  }
  return "bell";
}

BlockEq::BandType BlockEq::bandTypeFromString(const juce::String& s) {
  if (s == "lowcut") return BandType::LowCut;
  if (s == "lowshelf") return BandType::LowShelf;
  if (s == "highshelf") return BandType::HighShelf;
  if (s == "highcut") return BandType::HighCut;
  // Unknown/removed types (e.g. "notch" from older state) fall back to bell;
  // coerceTypeForBand then snaps it to the band's role.
  return BandType::Bell;
}
