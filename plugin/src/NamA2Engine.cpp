// Runs every A2 model on the simd engine of nam-a2-engine, by registering it
// as NeuralAmpModelerCore's A2 implementation before main(). The NAM library
// is linked whole, so this registration is in every binary that loads models.
#include "a2_engine_install.h"

namespace {
const bool kInstalled = (nam_a2_engine::install(), true);
}  // namespace
