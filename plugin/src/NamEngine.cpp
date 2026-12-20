#include "NamEngine.h"
#include "NAM/slimmable.h"
#include "RtWorkerPool.h"
#include "StageProfiler.h"
#include <atomic>
#include <stdexcept>

NamEngine::NamEngine(std::vector<std::unique_ptr<nam::DSP>> modelInstances, int factor,
                     int voiceCount)
    : instances(std::move(modelInstances)), oversampleFactor(factor), voices(voiceCount) {
  if (instances.empty())
    throw std::invalid_argument("NamEngine needs at least one model instance");
  for (const auto& instance : instances) {
    if (instance == nullptr)
      throw std::invalid_argument("NAM model cannot be null");
  }
  if (factor < 1)
    throw std::invalid_argument("NamEngine oversampling factor must be >= 1");
  if (voices < 1 || voices > kMaxVoices)
    throw std::invalid_argument("NamEngine voice count must be 1 or 2");
  const auto count = static_cast<int>(instances.size());
  if (count % voices != 0)
    throw std::invalid_argument("NamEngine instance count must be a multiple of the voice count");
  phases = count / voices;
  if (phases != 1 && phases != factor)
    throw std::invalid_argument("NamEngine phases per voice must be 1 or the oversampling factor");
  // The flat voice × phase fork publishes one job per instance.
  if (count > RtWorkerPool::kMaxJobs)
    throw std::invalid_argument("NamEngine instance count exceeds the worker pool's job limit");

  // Informational only; the chain domain runs the model at the chain rate
  // regardless (the loader logs a warning on mismatch).
  try {
    modelSampleRate = primary().GetExpectedSampleRate();
  } catch (...) {
    modelSampleRate = kChainBaseSampleRate;
  }
}

std::unique_ptr<NamEngine> NamEngine::fromA2Tiers(const nlohmann::json& config,
                                                    int factor, int voices, double size) {
  auto pair = NamTiers::read(config);
  if (!pair)
    return {};
  if (voices < 1 || voices > kMaxVoices || factor < 1 || factor > RtWorkerPool::kMaxJobs / voices)
    throw std::invalid_argument("Invalid A2 bank size");

  size = juce::jlimit(0.0, 1.0, size);
  auto engine = std::make_unique<NamEngine>(
      pair->make(static_cast<size_t>(factor * voices), size), factor, voices);
  engine->tiers = std::move(pair);
  engine->requestedSlimmableSize = size;
  return engine;
}

// Feed a model in slices of the size it was prepared for (models stream
// statefully, so slicing is exact).
static void processInSlices(nam::DSP& model, NAM_SAMPLE* input, NAM_SAMPLE* output, int frames) {
  for (int offset = 0; offset < frames; offset += NamEngine::kMaxInstanceBlockSize) {
    NAM_SAMPLE* inputPtrs[] = {input + offset};
    NAM_SAMPLE* outputPtrs[] = {output + offset};
    model.process(inputPtrs, outputPtrs,
                  juce::jmin(NamEngine::kMaxInstanceBlockSize, frames - offset));
  }
}

void NamEngine::prepare(int newMaxBlockSize) {
  maxBlockSize = newMaxBlockSize;

  const auto slotCount = instances.size();
  // +1: a carried phase offset can hand one phase an extra frame when a
  // defensive slice isn't divisible by the phase count.
  const size_t perPhaseCapacity = static_cast<size_t>(maxBlockSize) / static_cast<size_t>(phases) + 1;
  slotInputs.assign(slotCount, std::vector<double>(perPhaseCapacity));
  slotOutputs.assign(slotCount, std::vector<double>(perPhaseCapacity));
  phaseFrames.assign(static_cast<size_t>(phases), 0);
  phaseOffset = 0;

  for (auto& instance : instances) {
    instance->ResetAndPrewarm(
        instanceSampleRate(), juce::jmin(static_cast<int>(perPhaseCapacity), kMaxInstanceBlockSize));

    // SlimmableContainer / SlimmableWavenet: after max buffer size is set on the
    // root DSP, SetSlimmableSize re-selects the active tier and ResetAndPrewarms
    // it (see NAM render tools and NeuralAmpModelerCore tests). Without this,
    // container models can stay on a stale or uninitialized sub-path.
    if (auto* slimmable = dynamic_cast<nam::SlimmableModel*>(instance.get()))
      slimmable->SetSlimmableSize(requestedSlimmableSize);
  }

  isPrepared = true;
}

NamEngine::TierChange NamEngine::planTier(double size) const {
  if (!needsTierSwitch(size))
    return {};
  return {tiers, instances.size(), isPrepared ? primary().GetMaxBufferSize() : 0, size, {}};
}

bool NamEngine::TierChange::prepare() {
  if (!weights)
    return true;
  try {
    bank = weights->make(count, target, frames);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

bool NamEngine::setSlimmableSize(double val, TierChange* prepared) {
  const double size = juce::jlimit(0.0, 1.0, val);
  if (needsTierSwitch(size)) {
    // All slots change together. Keep the old bank and requested size if
    // even the last voice cannot be allocated. No change to phaseOffset.
    if (prepared) {
      // A newer model or device prepare can invalidate an in-flight plan.
      if (prepared->weights != tiers || prepared->bank.size() != instances.size() ||
          prepared->frames != (isPrepared ? primary().GetMaxBufferSize() : 0) ||
          tiers->lite(prepared->target) != tiers->lite(size))
        return false;
      instances.swap(prepared->bank);
      prepared->weights.reset();  // one use, even if the player switches back
    } else {
      auto immediate = planTier(size);
      if (!immediate.prepare())
        return false;
      instances.swap(immediate.bank);
    }
  } else if (!tiers && isPrepared) {
    for (auto& instance : instances) {
      if (auto* slimmable = dynamic_cast<nam::SlimmableModel*>(instance.get()))
        slimmable->SetSlimmableSize(size);
    }
  }
  requestedSlimmableSize = size;
  return true;
}

void NamEngine::process(juce::AudioBuffer<float>& buffer, RtWorkerPool* pool, Voices voiceMode) {
  T3K_PROFILE_STAGE("NamModel");
  if (!isPrepared || maxBlockSize < 1) {
    throw std::runtime_error("NamEngine must be prepared before processing");
  }

  const int numSamples = buffer.getNumSamples();
  const int numChannels = buffer.getNumChannels();

  // Which voices run, and which reach the output. Channel 0 always has
  // voice 0. Voice 1 owns channel 1 only when asked (Two), on a two-voice
  // engine, with a stereo buffer; while warming it runs on channel 0's
  // input and its output is dropped. Every other combination is the classic
  // mono path (voice 0, then fan out), so a single-voice engine is
  // unaffected by the mode and a two-voice engine never processes a
  // mirrored channel twice for nothing.
  const bool twoVoices = voiceMode == Voices::Two && voices > 1 && numChannels > 1;
  const bool warming = voiceMode == Voices::Warming && voices > 1;
  const int activeVoices = (twoVoices || warming) ? 2 : 1;
  const int outputVoices = twoVoices ? 2 : 1;
  const int jobCount = activeVoices * phases;

  // NAM models are mono: each active voice processes its own channel.
  // Buffers larger than the prepared size are run in prepared-size slices
  // (models stream statefully, so slicing is exact); throwing here would
  // permanently disable the block when a startup prepare races the host's
  // actual block size.
  for (int offset = 0; offset < numSamples; offset += maxBlockSize) {
    const int chunk = juce::jmin(maxBlockSize, numSamples - offset);

    // Deinterleave each active channel into its voice's per-phase streams
    // (single phase = one stream = a straight copy). This doubles as the
    // float → double conversion. Both voices see the same phase walk, so
    // phaseFrames is computed once from voice 0.
    std::fill(phaseFrames.begin(), phaseFrames.end(), 0);
    for (int v = 0; v < activeVoices; ++v) {
      const float* channel = buffer.getReadPointer(twoVoices ? v : 0) + offset;
      int phase = phaseOffset;
      int frames[RtWorkerPool::kMaxJobs] = {};
      for (int i = 0; i < chunk; ++i) {
        slotInputs[static_cast<size_t>(slotIndex(v, phase))][static_cast<size_t>(frames[phase]++)] =
            static_cast<double>(channel[i]);
        if (++phase == phases)
          phase = 0;
      }
      if (v == 0)
        for (int p = 0; p < phases; ++p)
          phaseFrames[static_cast<size_t>(p)] = frames[p];
    }

    if (pool != nullptr && jobCount > 1) {
      // Fork every (voice, phase) job across the pool (see the header
      // comment): each job touches only its own instance and buffers, so
      // any schedule produces the same bits as the serial loop below.
      // Exceptions can't cross threads, so a job traps its own and the
      // joiner rethrows once all jobs are done; the caller's RT failure
      // handling (disable the block, log off-thread) works exactly as for
      // a serial throw.
      struct SlotJob {
        nam::DSP* model;
        NAM_SAMPLE* input;
        NAM_SAMPLE* output;
        int frames;
        std::atomic<bool>* failed;
      };
      std::atomic<bool> jobFailed{false};
      jassert(jobCount <= RtWorkerPool::kMaxJobs);  // enforced by the constructor
      SlotJob jobs[RtWorkerPool::kMaxJobs];
      void* ctxs[RtWorkerPool::kMaxJobs];
      for (int v = 0; v < activeVoices; ++v) {
        for (int p = 0; p < phases; ++p) {
          const int job = slotIndex(v, p);
          const auto slot = static_cast<size_t>(job);
          jobs[job] = {instances[slot].get(), slotInputs[slot].data(), slotOutputs[slot].data(),
                       phaseFrames[static_cast<size_t>(p)], &jobFailed};
          ctxs[job] = &jobs[job];
        }
      }
      pool->forkJoin(
          [](void* ctx) {
            auto& j = *static_cast<SlotJob*>(ctx);
            if (j.frames <= 0)
              return;
            T3K_PROFILE_STAGE("NamPhase");
            try {
              processInSlices(*j.model, j.input, j.output, j.frames);
            } catch (...) {
              j.failed->store(true, std::memory_order_release);
            }
          },
          ctxs, jobCount);
      if (jobFailed.load(std::memory_order_acquire))
        throw std::runtime_error("NAM phase processing failed");
    } else {
      for (int v = 0; v < activeVoices; ++v) {
        for (int p = 0; p < phases; ++p) {
          const int frames = phaseFrames[static_cast<size_t>(p)];
          if (frames <= 0)
            continue;
          const auto slot = static_cast<size_t>(slotIndex(v, p));
          processInSlices(*instances[slot], slotInputs[slot].data(), slotOutputs[slot].data(),
                          frames);
        }
      }
    }

    // Reinterleave each voice back onto its channel (and convert to float).
    // A warming voice's output goes nowhere.
    for (int v = 0; v < outputVoices; ++v) {
      float* channel = buffer.getWritePointer(v) + offset;
      int phase = phaseOffset;
      int frames[RtWorkerPool::kMaxJobs] = {};
      for (int i = 0; i < chunk; ++i) {
        channel[i] = static_cast<float>(
            slotOutputs[static_cast<size_t>(slotIndex(v, phase))][static_cast<size_t>(frames[phase]++)]);
        if (++phase == phases)
          phase = 0;
      }
    }

    phaseOffset = (phaseOffset + chunk) % phases;
  }

  // Mono path: fan voice 0's result out to the other channels. With two
  // voices channel 1 already carries voice 1's output and is left alone.
  for (int ch = outputVoices; ch < numChannels; ++ch) {
    buffer.copyFrom(ch, 0, buffer, 0, 0, numSamples);
  }
}
