#pragma once

// Interleaved PCM conversion between the USB wire format and float, for the
// Type I PCM subslot sizes interfaces use. All are little-endian and signed:
//
//   subslot 2: 16-bit samples
//   subslot 3: packed 24-bit samples
//   subslot 4: a 32-bit word with the sample left-justified, so 24-bit audio
//              sits in bytes 1..3 and byte 0 is padding. Devices read the
//              word at full 32-bit scale (as Linux's S32_LE does): a
//              right-justified write comes out of the converter as a
//              half-rectified, DC-lifted square wave.
//
// The float side works at 24 bits, which is all a float holds exactly.

#include <cstddef>
#include <cstdint>

namespace t3k::usb::pcm {

/** True for the subslot sizes the converters handle. */
constexpr bool supportedSubslot(int subslotBytes) {
  return subslotBytes >= 2 && subslotBytes <= 4;
}

/** Wire (interleaved, subslotBytes per sample) -> float in [-1, 1). */
void wireToFloat(const uint8_t* src, float* dst, size_t frames, int channels,
                 int subslotBytes);

/** Float -> wire. Values outside [-1, 1) clip to the representable range so a
    DSP overshoot cannot wrap into a full-scale glitch. */
void floatToWire(const float* src, uint8_t* dst, size_t frames, int channels,
                 int subslotBytes);

/** Signed 24-bit value in [-2^23, 2^23) to float, both packings' common core. */
constexpr float int24ToFloat(int32_t v) {
  return static_cast<float>(v) * (1.0f / 8388608.0f);
}

/** Float to signed 24-bit, clipping at the rails. */
constexpr int32_t floatToInt24(float f) {
  // A NaN would fall through both comparisons and convert through undefined
  // behaviour; in practice that emits full-scale garbage (heard as white
  // noise). Silence is the safe wire value.
  if (f != f) return 0;
  const float scaled = f * 8388608.0f;
  if (scaled >= 8388607.0f) return 8388607;
  if (scaled <= -8388608.0f) return -8388608;
  return static_cast<int32_t>(scaled);
}

}  // namespace t3k::usb::pcm
