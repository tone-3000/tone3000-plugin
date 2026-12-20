#pragma once

#include "NAM/dsp.h"
#include <memory>
#include <optional>
#include <vector>

// The ordinary Core container keeps a complete Lite and Full engine in
// every (voice, phase). For the standard A2 pair, keep the two original
// weight streams once and materialise only the selected DSPs. A request
// within the current tier must leave the running histories untouched.
class NamTiers {
public:
  using Bank = std::vector<std::unique_ptr<nam::DSP>>;

  // Returns null for everything outside the canonical pair. The caller
  // then uses Core's general loader, including its normal diagnostics.
  static std::unique_ptr<NamTiers> read(const nlohmann::json& config);
  bool lite(double size) const { return size < breakpoint; }

  // Loader / muted chain edit only. All instances are independent. If
  // preparation fails, the caller still owns the entire previous bank.
  Bank make(size_t count, double size, int maxFrames = 0) const;

  // Exact payload sizes in the linked SIMD implementation. Excludes
  // object headers, allocator overhead and shared host buffers.
  static size_t historyBytes(bool lite);
  size_t weightBytes() const;

private:
  double breakpoint = 0.5;
  std::vector<float> liteWeights, fullWeights;
  std::optional<double> inputLevel, outputLevel, loudness;
};
