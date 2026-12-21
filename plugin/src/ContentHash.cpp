#include "ContentHash.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace t3k::content_hash {

namespace {

using json = nlohmann::json;

constexpr char kNamTag[] = "nam-content-v1";
constexpr char kIrTag[] = "ir-content-v1";

// SHA-256 (FIPS 180-4), fed in pieces.
class Sha256 {
public:
  void update(const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    length_ += size;
    while (size > 0) {
      const size_t take = std::min(size, block_.size() - filled_);
      std::memcpy(block_.data() + filled_, bytes, take);
      filled_ += take;
      bytes += take;
      size -= take;
      if (filled_ == block_.size()) {
        compress();
        filled_ = 0;
      }
    }
  }

  // Lowercase hex of the digest. The hasher is spent afterwards.
  std::string hex() {
    const uint64_t bits = length_ * 8;
    const uint8_t one = 0x80, zero = 0;
    update(&one, 1);
    while (filled_ != 56)
      update(&zero, 1);
    uint8_t lengthBytes[8];
    for (int i = 0; i < 8; ++i)
      lengthBytes[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    update(lengthBytes, 8);

    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const uint32_t word : state_)
      for (int shift = 28; shift >= 0; shift -= 4)
        out.push_back(kDigits[(word >> shift) & 0xf]);
    return out;
  }

private:
  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

  void compress() {
    static constexpr uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
      w[i] = static_cast<uint32_t>(block_[4 * i]) << 24 | static_cast<uint32_t>(block_[4 * i + 1]) << 16 |
             static_cast<uint32_t>(block_[4 * i + 2]) << 8 | static_cast<uint32_t>(block_[4 * i + 3]);
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t t1 = h + s1 + ((e & f) ^ (~e & g)) + k[i] + w[i];
      const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<uint32_t, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::array<uint8_t, 64> block_{};
  size_t filled_ = 0;
  uint64_t length_ = 0;
};

// A recipe's tag opens both the hashed bytes (with its terminating zero)
// and the printed value, so hashes of different recipes never look alike.
template <size_t N>
void openWithTag(Sha256& hash, const char (&tag)[N]) {
  hash.update(tag, N);
}

std::string tagged(const char* tag, Sha256& hash) { return std::string(tag) + ":" + hash.hex(); }

// NAM

// Containers nest a level or two in practice. The cap keeps a hostile file
// from walking the stack off its end; anything deeper is unhashable.
constexpr int kMaxDepth = 64;

bool isNumber(const json& v) { return v.is_number(); }  // a JSON boolean is not a number

// The reference treats a missing, null or otherwise empty `config` as an
// empty object.
bool isEmptyValue(const json& v) {
  if (v.is_null()) return true;
  if (v.is_boolean()) return !v.get<bool>();
  if (v.is_number()) return v.get<double>() == 0.0;
  if (v.is_string()) return v.get_ref<const std::string&>().empty();
  return v.empty();
}

// One weight as the float32 an engine loads it at, or nothing when it is not
// a finite number that fits one.
std::optional<float> toFloat32(const json& weight) {
  if (!isNumber(weight)) return std::nullopt;
  const double value = weight.get<double>();
  if (!std::isfinite(value)) return std::nullopt;
  // The largest float32 plus half a step: from here up, rounding to the
  // nearest float32 gives infinity.
  constexpr double kOverflow = 0x1.ffffffp127;
  const double magnitude = std::fabs(value);
  if (magnitude >= kOverflow) return std::nullopt;
  if (magnitude > FLT_MAX) return value < 0 ? -FLT_MAX : FLT_MAX;
  const float rounded = static_cast<float>(value);
  return rounded == 0.0f ? 0.0f : rounded;  // -0 as +0
}

// u64le(N), then each weight as f32le.
bool hashLeaf(Sha256& hash, const json& weights) {
  if (!weights.is_array() || weights.empty()) return false;
  std::vector<uint8_t> bytes(8 + 4 * weights.size());
  const uint64_t count = weights.size();
  for (int i = 0; i < 8; ++i)
    bytes[static_cast<size_t>(i)] = static_cast<uint8_t>(count >> (8 * i));
  size_t at = 8;
  for (const auto& weight : weights) {
    const auto value = toFloat32(weight);
    if (!value) return false;
    uint32_t bits;
    std::memcpy(&bits, &*value, sizeof(bits));
    for (int i = 0; i < 4; ++i)
      bytes[at++] = static_cast<uint8_t>(bits >> (8 * i));
  }
  hash.update(bytes.data(), bytes.size());
  return true;
}

// Every leaf under `model`, depth-first, children in hashing order.
bool hashModel(Sha256& hash, const json& model, int depth) {
  if (!model.is_object() || depth > kMaxDepth) return false;

  static const json kNoConfig = json::object();
  const auto configAt = model.find("config");
  const json& config = configAt == model.end() || isEmptyValue(*configAt) ? kNoConfig : *configAt;
  if (!config.is_object()) return false;

  const auto architectureAt = model.find("architecture");
  const std::string architecture = architectureAt != model.end() && architectureAt->is_string()
                                       ? architectureAt->get<std::string>()
                                       : std::string();

  if (architecture == "SlimmableContainer") {
    const auto submodels = config.find("submodels");
    if (submodels == config.end() || !submodels->is_array() || submodels->empty()) return false;
    std::vector<std::pair<double, const json*>> ordered;
    for (const auto& submodel : *submodels) {
      if (!submodel.is_object()) return false;
      const auto maxValue = submodel.find("max_value");
      if (maxValue == submodel.end() || !isNumber(*maxValue)) return false;
      const auto child = submodel.find("model");
      ordered.emplace_back(maxValue->get<double>(), child == submodel.end() ? nullptr : &*child);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 1; i < ordered.size(); ++i)
      if (ordered[i].first == ordered[i - 1].first) return false;
    for (const auto& [maxValue, child] : ordered)
      if (child == nullptr || !hashModel(hash, *child, depth + 1)) return false;
    return true;
  }

  if (architecture == "Sequential") {
    const auto models = config.find("models");
    if (models == config.end() || !models->is_array() || models->empty()) return false;
    for (const auto& child : *models)
      if (!hashModel(hash, child, depth + 1)) return false;
    return true;
  }

  const auto weights = model.find("weights");
  return weights != model.end() && hashLeaf(hash, *weights);
}

// IR

uint32_t u32le(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}
bool isFourCc(const uint8_t* p, const char* id) { return std::memcmp(p, id, 4) == 0; }

struct DataChunk {
  size_t offset = 0;
  size_t size = 0;
};

// The `data` chunk of a RIFF/WAVE file, by the walk TONE3000 hashes an
// upload with: the same files are WAVs, and the same bytes are their audio.
std::optional<DataChunk> findWavData(const uint8_t* wav, size_t size) {
  constexpr size_t kSmallestWav = 44;
  constexpr int kMaxChunks = 256;
  constexpr size_t kFormatBody = 16;
  if (size < kSmallestWav || !isFourCc(wav, "RIFF") || !isFourCc(wav + 8, "WAVE")) return std::nullopt;

  bool hasFormat = false;
  uint32_t byteRate = 0;
  std::optional<DataChunk> data;
  uint64_t offset = 12;
  for (int scanned = 0; scanned < kMaxChunks && offset + 8 <= size; ++scanned) {
    const uint8_t* header = wav + offset;
    const uint64_t chunkSize = u32le(header + 4);
    const uint64_t body = offset + 8;
    if (isFourCc(header, "fmt ")) {
      if (std::min<uint64_t>(chunkSize, size - body) >= kFormatBody) {
        hasFormat = true;
        byteRate = u32le(wav + body + 8);
      }
    } else if (isFourCc(header, "data")) {
      data = DataChunk{static_cast<size_t>(body), static_cast<size_t>(chunkSize)};
      if (hasFormat) break;
    }
    offset = body + chunkSize + (chunkSize % 2);  // chunks are word-aligned
  }
  if (!hasFormat || byteRate == 0 || !data) return std::nullopt;

  // A streamed WAV declares no length (0, or all ones): its audio is the
  // rest of the file.
  if (data->size == 0 || data->size == 0xffffffffu) data->size = size - data->offset;
  if (data->size == 0 || data->size > size - data->offset) return std::nullopt;
  return data;
}

}  // namespace

std::string nam(const nlohmann::json& model) {
  Sha256 hash;
  openWithTag(hash, kNamTag);
  if (!hashModel(hash, model, 0)) return {};
  return tagged(kNamTag, hash);
}

std::string ir(const void* wav, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(wav);
  const auto data = findWavData(bytes, size);
  if (!data) return {};
  Sha256 hash;
  openWithTag(hash, kIrTag);
  hash.update(bytes + data->offset, data->size);
  return tagged(kIrTag, hash);
}

}  // namespace t3k::content_hash
