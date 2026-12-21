// Content hashes: the fingerprint of what a model file plays, independent of
// its name and metadata. TONE3000 stores one per catalog model, so a local
// file's hash finds the model it is a copy of (GET /models/lookup).
//
//   NAM  "nam-content-v1:" + hex(SHA-256("nam-content-v1" 0x00, then for each
//        leaf model, depth-first: u64le(N) f32le(w[0]) ... f32le(w[N-1])))
//        A leaf owns its weights. A SlimmableContainer is walked from its
//        smallest max_value to its largest, a Sequential in processing
//        order. Each weight is rounded to a float32, with -0 written as +0.
//        The recipe and its test vectors are NAM's
//        (nam.models.content_hash, the `weights_hash` a trainer writes).
//
//   IR   "ir-content-v1:" + hex(SHA-256("ir-content-v1" 0x00, then the WAV's
//        `data` chunk as stored)). Retagging the file or reordering its
//        other chunks keeps the hash; re-encoding or resampling changes it.
//
// Standard library and nlohmann only: no JUCE, so it runs anywhere a .nam
// can be parsed.
#pragma once

#include <cstddef>
#include <string>

#include "json.hpp"

namespace t3k::content_hash {

// The hash of a parsed .nam. "" when the model is unhashable: a leaf with no
// weights, a malformed container (no children, or two submodels sharing a
// max_value), or a weight that is not a finite float32.
std::string nam(const nlohmann::json& model);

// The hash of an IR from its WAV file bytes. "" when they are not a RIFF/WAVE
// file with a format and a whole `data` chunk.
std::string ir(const void* wav, size_t size);

}  // namespace t3k::content_hash
