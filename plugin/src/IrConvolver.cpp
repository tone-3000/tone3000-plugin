#include "IrConvolver.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if JUCE_USE_SSE_INTRINSICS
#include <emmintrin.h>
#elif JUCE_USE_ARM_NEON
#include <arm_neon.h>
#endif

namespace {

constexpr int kBlock = IrConvolver::kBlock;

// Four floats, on the instructions every x86-64 or arm64 processor has.
#if JUCE_USE_SSE_INTRINSICS
struct Float4 {
  __m128 v;
  static Float4 load(const float* p) noexcept { return {_mm_loadu_ps(p)}; }
  static Float4 fill(float x) noexcept { return {_mm_set1_ps(x)}; }
  void store(float* p) const noexcept { _mm_storeu_ps(p, v); }
  friend Float4 operator+(Float4 a, Float4 b) noexcept { return {_mm_add_ps(a.v, b.v)}; }
  friend Float4 operator-(Float4 a, Float4 b) noexcept { return {_mm_sub_ps(a.v, b.v)}; }
  friend Float4 operator*(Float4 a, Float4 b) noexcept { return {_mm_mul_ps(a.v, b.v)}; }
  static void transpose(Float4& a, Float4& b, Float4& c, Float4& d) noexcept {
    _MM_TRANSPOSE4_PS(a.v, b.v, c.v, d.v);
  }
};
#elif JUCE_USE_ARM_NEON
struct Float4 {
  float32x4_t v;
  static Float4 load(const float* p) noexcept { return {vld1q_f32(p)}; }
  static Float4 fill(float x) noexcept { return {vdupq_n_f32(x)}; }
  void store(float* p) const noexcept { vst1q_f32(p, v); }
  friend Float4 operator+(Float4 a, Float4 b) noexcept { return {vaddq_f32(a.v, b.v)}; }
  friend Float4 operator-(Float4 a, Float4 b) noexcept { return {vsubq_f32(a.v, b.v)}; }
  friend Float4 operator*(Float4 a, Float4 b) noexcept { return {vmulq_f32(a.v, b.v)}; }
  static void transpose(Float4& a, Float4& b, Float4& c, Float4& d) noexcept {
    const auto ab = vtrnq_f32(a.v, b.v), cd = vtrnq_f32(c.v, d.v);
    a.v = vcombine_f32(vget_low_f32(ab.val[0]), vget_low_f32(cd.val[0]));
    b.v = vcombine_f32(vget_low_f32(ab.val[1]), vget_low_f32(cd.val[1]));
    c.v = vcombine_f32(vget_high_f32(ab.val[0]), vget_high_f32(cd.val[0]));
    d.v = vcombine_f32(vget_high_f32(ab.val[1]), vget_high_f32(cd.val[1]));
  }
};
#else
struct Float4 {
  float v[4];
  static Float4 load(const float* p) noexcept { return {{p[0], p[1], p[2], p[3]}}; }
  static Float4 fill(float x) noexcept { return {{x, x, x, x}}; }
  void store(float* p) const noexcept { std::copy(v, v + 4, p); }
  template <typename Fn>
  static Float4 zip(const Float4& a, const Float4& b, Fn fn) noexcept {
    return {{fn(a.v[0], b.v[0]), fn(a.v[1], b.v[1]), fn(a.v[2], b.v[2]), fn(a.v[3], b.v[3])}};
  }
  friend Float4 operator+(Float4 a, Float4 b) noexcept { return zip(a, b, std::plus<float>()); }
  friend Float4 operator-(Float4 a, Float4 b) noexcept { return zip(a, b, std::minus<float>()); }
  friend Float4 operator*(Float4 a, Float4 b) noexcept {
    return zip(a, b, std::multiplies<float>());
  }
  static void transpose(Float4& a, Float4& b, Float4& c, Float4& d) noexcept {
    Float4* rows[] = {&a, &b, &c, &d};
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < i; ++j)
        std::swap(rows[i]->v[j], rows[j]->v[i]);
  }
};
#endif

struct Complex4 {
  Float4 re, im;
  static Complex4 load(const float* re, const float* im) noexcept {
    return {Float4::load(re), Float4::load(im)};
  }
  void store(float* toRe, float* toIm) const noexcept {
    re.store(toRe);
    im.store(toIm);
  }
  friend Complex4 operator+(Complex4 a, Complex4 b) noexcept { return {a.re + b.re, a.im + b.im}; }
  friend Complex4 operator-(Complex4 a, Complex4 b) noexcept { return {a.re - b.re, a.im - b.im}; }
  friend Complex4 operator*(Complex4 a, Complex4 b) noexcept {
    return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re};
  }
};

// Transforms two blocks of real samples as one block of complex ones.
//
// Multiplying two polynomials modulo z^(2N) + 1 is a circular convolution of
// length 2N in which whatever wraps around comes back negated. Modulo that
// polynomial's factor z^N - i, the real blocks (a, b) are the N complex
// numbers a + ib, and scaling sample n by exp(i pi n / 2N) turns the product
// into a plain circular convolution, which an N-point FFT computes. Only the
// second block of the result is used (overlap-save), and nothing wraps into
// it. All N bins are ordinary complex products: no DC and Nyquist special
// case and no split of a real spectrum.
class BlockTransform {
public:
  BlockTransform() {
    const double pi = juce::MathConstants<double>::pi;
    for (int n = 0; n < kBlock; ++n) {
      weightRe[n] = static_cast<float>(std::cos(pi * n / (2 * kBlock)));
      weightIm[n] = static_cast<float>(std::sin(pi * n / (2 * kBlock)));
    }
    for (int n = 0; n < kBlock / 4; ++n)
      for (int power = 1; power <= 3; ++power) {
        const double angle = -2.0 * pi * n * power / kBlock;
        twiddleRe[power - 1][n] = static_cast<float>(std::cos(angle));
        twiddleIm[power - 1][n] = static_cast<float>(std::sin(angle));
      }
  }

  void forward(const float* blocks, float* re, float* im) const noexcept {
    for (int n = 0; n < kBlock; n += 4)
      (Complex4::load(blocks + n, blocks + kBlock + n) * Complex4::load(weightRe + n, weightIm + n))
          .store(re + n, im + n);
    fft(re, im);
  }

  /** The second block of the inverse, kBlock times too large. Overwrites the
      spectrum. */
  void inverseSecondBlock(float* re, float* im, float* block) const noexcept {
    fft(im, re);  // swapping the parts on the way in and out inverts the transform
    for (int n = 0; n < kBlock; n += 4)
      (Float4::load(im + n) * Float4::load(weightRe + n) -
       Float4::load(re + n) * Float4::load(weightIm + n))
          .store(block + n);
  }

private:
  // Radix-4 Stockham FFT: four passes that sort as they go.
  void fft(float* re, float* im) const noexcept {
    static_assert(kBlock == 256, "four radix-4 passes");
    float scratchRe[kBlock], scratchIm[kBlock];
    float *fromRe = re, *fromIm = im, *toRe = scratchRe, *toIm = scratchIm;
    constexpr int quarter = kBlock / 4;

    const auto butterfly = [&](int at, const Complex4(&twiddle)[3], Complex4(&out)[4]) {
      const auto a = Complex4::load(fromRe + at, fromIm + at);
      const auto b = Complex4::load(fromRe + at + quarter, fromIm + at + quarter);
      const auto c = Complex4::load(fromRe + at + 2 * quarter, fromIm + at + 2 * quarter);
      const auto d = Complex4::load(fromRe + at + 3 * quarter, fromIm + at + 3 * quarter);
      const auto ac = a + c, bd = b + d, acDiff = a - c, bdDiff = b - d;
      out[0] = ac + bd;
      out[1] = Complex4{acDiff.re + bdDiff.im, acDiff.im - bdDiff.re} * twiddle[0];
      out[2] = (ac - bd) * twiddle[1];
      out[3] = Complex4{acDiff.re - bdDiff.im, acDiff.im + bdDiff.re} * twiddle[2];
    };

    // The first pass interleaves its four outputs sample by sample.
    for (int n = 0; n < quarter; n += 4) {
      const Complex4 twiddle[3] = {Complex4::load(twiddleRe[0] + n, twiddleIm[0] + n),
                                   Complex4::load(twiddleRe[1] + n, twiddleIm[1] + n),
                                   Complex4::load(twiddleRe[2] + n, twiddleIm[2] + n)};
      Complex4 out[4];
      butterfly(n, twiddle, out);
      Float4::transpose(out[0].re, out[1].re, out[2].re, out[3].re);
      Float4::transpose(out[0].im, out[1].im, out[2].im, out[3].im);
      for (int i = 0; i < 4; ++i)
        out[i].store(toRe + 4 * (n + i), toIm + 4 * (n + i));
    }
    // The others in runs of 4, 16 and 64.
    for (int run = 4; run < kBlock; run *= 4) {
      std::swap(fromRe, toRe);
      std::swap(fromIm, toIm);
      for (int n = 0; n < quarter; n += run) {
        const Complex4 twiddle[3] = {
            {Float4::fill(twiddleRe[0][n]), Float4::fill(twiddleIm[0][n])},
            {Float4::fill(twiddleRe[1][n]), Float4::fill(twiddleIm[1][n])},
            {Float4::fill(twiddleRe[2][n]), Float4::fill(twiddleIm[2][n])}};
        for (int i = 0; i < run; i += 4) {
          Complex4 out[4];
          butterfly(n + i, twiddle, out);
          for (int k = 0; k < 4; ++k)
            out[k].store(toRe + 4 * n + k * run + i, toIm + 4 * n + k * run + i);
        }
      }
    }
    jassert(toRe == re);
  }

  float weightRe[kBlock], weightIm[kBlock];
  float twiddleRe[3][kBlock / 4], twiddleIm[3][kBlock / 4];
};

const BlockTransform transform;

// A spectrum is kBlock complex bins. The spectra of one kernel or channel are
// stored band by band, and in a band partition by partition, the order in
// which they are multiplied: kBand real parts, then kBand imaginary parts.
constexpr int kBand = 16;
constexpr int kBands = kBlock / kBand;
constexpr int kSpectrum = 2 * kBlock;

void storeSpectrum(const float* re, const float* im, float* spectra, int partitions, int index) {
  for (int band = 0; band < kBands; ++band) {
    float* to = spectra + (band * partitions + index) * 2 * kBand;
    std::copy_n(re + band * kBand, kBand, to);
    std::copy_n(im + band * kBand, kBand, to + kBand);
  }
}

// product += x[i] * h[i] over `count` partitions of one band.
void multiplyAdd(const float* x, const float* h, int count, float* product) noexcept {
  auto re0 = Float4::load(product), re1 = Float4::load(product + 4);
  auto re2 = Float4::load(product + 8), re3 = Float4::load(product + 12);
  auto im0 = Float4::load(product + 16), im1 = Float4::load(product + 20);
  auto im2 = Float4::load(product + 24), im3 = Float4::load(product + 28);
  const auto add = [&x, &h](int at, Float4& re, Float4& im) {
    const auto xRe = Float4::load(x + at), xIm = Float4::load(x + kBand + at);
    const auto hRe = Float4::load(h + at), hIm = Float4::load(h + kBand + at);
    re = re + xRe * hRe - xIm * hIm;
    im = im + xRe * hIm + xIm * hRe;
  };
  for (; count > 0; --count, x += 2 * kBand, h += 2 * kBand) {
    add(0, re0, im0);
    add(4, re1, im1);
    add(8, re2, im2);
    add(12, re3, im3);
  }
  re0.store(product), re1.store(product + 4), re2.store(product + 8), re3.store(product + 12);
  im0.store(product + 16), im1.store(product + 20), im2.store(product + 24),
      im3.store(product + 28);
}

// The kBlock taps of `head` (last one first) against the input that ends with
// the sample at x + kBlock - 1.
float filterSample(const float* x, const float* head) noexcept {
  auto sum0 = Float4::fill(0.0f), sum1 = sum0, sum2 = sum0, sum3 = sum0;
  for (int n = 0; n < kBlock; n += 16) {
    sum0 = sum0 + Float4::load(x + n) * Float4::load(head + n);
    sum1 = sum1 + Float4::load(x + n + 4) * Float4::load(head + n + 4);
    sum2 = sum2 + Float4::load(x + n + 8) * Float4::load(head + n + 8);
    sum3 = sum3 + Float4::load(x + n + 12) * Float4::load(head + n + 12);
  }
  float sum[4];
  ((sum0 + sum1) + (sum2 + sum3)).store(sum);
  return (sum[0] + sum[1]) + (sum[2] + sum[3]);
}

}  // namespace

IrConvolver::IrConvolver(const juce::AudioBuffer<float>& ir)
    : partitions((juce::jmax(0, ir.getNumSamples() - kBlock) + kBlock - 1) / kBlock),
      kernels(static_cast<size_t>(juce::jlimit(1, 2, ir.getNumChannels()))) {
  const int taps = ir.getNumSamples();
  for (size_t ch = 0; ch < kernels.size(); ++ch) {
    auto& kernel = kernels[ch];
    const float* samples = ir.getReadPointer(static_cast<int>(ch));
    std::reverse_copy(samples, samples + juce::jmin(taps, kBlock),
                      kernel.head.end() - juce::jmin(taps, kBlock));
    kernel.spectra.assign(static_cast<size_t>(partitions * kSpectrum), 0.0f);
    for (int p = 0; p < partitions; ++p) {
      const int start = (p + 1) * kBlock;
      float blocks[2 * kBlock] = {}, re[kBlock], im[kBlock];
      // The inverse transform's scale goes into the kernel.
      juce::FloatVectorOperations::copyWithMultiply(blocks, samples + start, 1.0f / kBlock,
                                                    juce::jmin(kBlock, taps - start));
      transform.forward(blocks, re, im);
      // Last partition first: input spectra are kept oldest first.
      storeSpectrum(re, im, kernel.spectra.data(), partitions, partitions - 1 - p);
    }
  }
  for (auto& channel : channels)
    channel.spectra.assign(static_cast<size_t>(partitions * kSpectrum), 0.0f);
}

void IrConvolver::reset() noexcept {
  for (auto& channel : channels) {
    channel.input.fill(0.0f);
    channel.tail.fill(0.0f);
    channel.product.fill(0.0f);
    std::fill(channel.spectra.begin(), channel.spectra.end(), 0.0f);
    channel.position = channel.slot = channel.bandsDone = 0;
  }
  channelsMatch = kernels.size() == 1;
  matchingFrames = 0;
}

void IrConvolver::process(const juce::dsp::AudioBlock<float>& block) noexcept {
  const int numSamples = static_cast<int>(block.getNumSamples());
  float* const left = block.getChannelPointer(0);
  float* const right = block.getNumChannels() > 1 ? block.getChannelPointer(1) : nullptr;

  const bool sameSignal =
      right != nullptr && kernels.size() == 1 &&
      std::memcmp(left, right, sizeof(float) * static_cast<size_t>(numSamples)) == 0;
  if (right != nullptr && channelsMatch && !sameSignal) {
    channels[1] = channels[0];  // equal sizes: copies, never allocates
    channelsMatch = false;
  }
  if (!channelsMatch) {
    // Everything a channel holds: the spectra, the input and the two blocks
    // of output in the making. They must match before this call, whose output
    // still depends on them.
    const int memory = (partitions + 4) * kBlock;
    channelsMatch = sameSignal && matchingFrames == memory;
    matchingFrames = sameSignal ? juce::jmin(memory, matchingFrames + numSamples) : 0;
  }

  processChannel(channels[0], kernels.front(), left, numSamples);
  if (right != nullptr) {
    if (channelsMatch)
      std::copy_n(left, numSamples, right);
    else
      processChannel(channels[1], kernels.back(), right, numSamples);
  }
}

void IrConvolver::processChannel(Channel& channel,
                                 const Kernel& kernel,
                                 float* samples,
                                 int numSamples) const noexcept {
  while (numSamples > 0) {
    const int start = channel.position;
    const int frames = juce::jmin(numSamples, kBlock - start);
    std::copy_n(samples, frames, channel.input.data() + kBlock + start);
    for (int i = 0; i < frames; ++i)
      samples[i] = filterSample(channel.input.data() + start + i + 1, kernel.head.data()) +
                   channel.tail[static_cast<size_t>(start + i)];
    channel.position = start + frames;
    if (partitions > 0)
      multiplyBands(channel, kernel, channel.position / kBand);
    if (channel.position == kBlock)
      finishBlock(channel, kernel);
    samples += frames;
    numSamples -= frames;
  }
}

// Bring the next block's products up to band `end`: every partition but the
// first, whose input is still coming in.
void IrConvolver::multiplyBands(Channel& channel, const Kernel& kernel, int end) const noexcept {
  constexpr int stride = 2 * kBand;
  const int newer = channel.slot;                   // spectra written since the ring wrapped
  const int older = partitions - 1 - channel.slot;  // the rest, minus the slot being replaced
  for (; channel.bandsDone < end; ++channel.bandsDone) {
    const float* x = channel.spectra.data() + channel.bandsDone * partitions * stride;
    const float* h = kernel.spectra.data() + channel.bandsDone * partitions * stride;
    float* product = channel.product.data() + channel.bandsDone * stride;
    std::fill_n(product, stride, 0.0f);
    multiplyAdd(x + (channel.slot + 1) * stride, h, older, product);
    multiplyAdd(x, h + older * stride, newer, product);
  }
}

void IrConvolver::finishBlock(Channel& channel, const Kernel& kernel) const noexcept {
  if (partitions > 0) {
    constexpr int stride = 2 * kBand;
    float re[kBlock], im[kBlock];
    transform.forward(channel.input.data(), re, im);
    storeSpectrum(re, im, channel.spectra.data(), partitions, channel.slot);
    for (int band = 0; band < kBands; ++band) {
      float* product = channel.product.data() + band * stride;
      multiplyAdd(channel.spectra.data() + (band * partitions + channel.slot) * stride,
                  kernel.spectra.data() + (band * partitions + partitions - 1) * stride, 1,
                  product);
      std::copy_n(product, kBand, re + band * kBand);
      std::copy_n(product + kBand, kBand, im + band * kBand);
    }
    transform.inverseSecondBlock(re, im, channel.tail.data());
    channel.slot = (channel.slot + 1) % partitions;
  }
  std::copy_n(channel.input.data() + kBlock, kBlock, channel.input.data());
  channel.position = channel.bandsDone = 0;
}
