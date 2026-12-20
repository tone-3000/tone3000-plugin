#include "DynamicAmp.h"
#include <algorithm>
#include <cmath>

namespace {
bool unitValue(const juce::var& value) {
  return (value.isDouble() || value.isInt() || value.isInt64()) &&
         static_cast<double>(value) >= 0.0 && static_cast<double>(value) <= 1.0;
}
}  // namespace

DynamicAmpSettings DynamicAmpSettings::make(const juce::var& models, const juce::String& manualAxis,
                                            int activeModelId, juce::String& error) {
  using namespace capturegrid;
  error.clear();
  auto fail = [&](const juce::String& reason) {
    error = reason;
    return DynamicAmpSettings{};
  };
  if (!models.isArray() || models.size() < 2 || models.size() > maxCaptures)
    return fail("Choose two to six captures.");

  auto layout = std::make_shared<Layout>();
  layout->models = models.clone();
  layout->manualAxis = manualAxis;
  std::vector<std::string> names;
  std::vector<Capture> captures;
  for (int i = 0; i < models.size(); ++i) {
    const auto& model = models[i];
    const int id = layout->id(i);
    if (id <= 0 || model["name"].toString().isEmpty() ||
        (id != activeModelId && model["model_url"].toString().isEmpty()))
      return fail("A capture is missing its name, ID or file.");
    for (int j = 0; j < i; ++j)
      if (id == layout->id(j))
        return fail("Choose distinct captures.");
    if (id == activeModelId)
      layout->anchor = i;
    names.push_back(model["name"].toString().toStdString());
    if (manualAxis == "custom") {
      Capture capture;
      capture.name = names.back();
      const auto& values = model["dynamicValues"];
      for (int a = 0; a < numAxes; ++a) {
        if (!values.hasProperty(ids[a]))
          continue;
        if (!unitValue(values[ids[a]]))
          return fail("Check the measured settings for each capture.");
        capture.values[a] = static_cast<float>(values[ids[a]]);
      }
      captures.push_back(capture);
    }
  }
  if (layout->anchor < 0)
    return fail("Include the current model in the selection.");
  if (manualAxis.isEmpty())
    layout->grid = infer(names);
  else if (manualAxis == "custom")
    layout->grid = build(captures);
  else {
    int a = 0;
    while (a < numAxes && manualAxis != ids[a])
      ++a;
    if (a == numAxes)
      return fail("Unknown control.");
    layout->grid = manual(models.size(), a);
  }
  if (!layout->grid.valid())
    return fail(layout->grid.error);
  layout->json = juce::JSON::toString(layout->models, true);
  return {layout, layout->grid.position(layout->anchor)};
}

void DynamicAmpSettings::write(juce::ValueTree& block) const {
  if (!layout)
    return;
  juce::ValueTree node("DynamicAmp");
  node.setProperty("models", layout->json, nullptr);
  node.setProperty("manualAxis", layout->manualAxis, nullptr);
  for (int a = 0; a < capturegrid::numAxes; ++a)
    if (layout->grid.active[a])
      node.setProperty(capturegrid::ids[a], position[a], nullptr);
  block.appendChild(node, nullptr);
}

DynamicAmpSettings DynamicAmpSettings::read(const juce::ValueTree& block, juce::String& error) {
  const auto node = block.getChildWithName("DynamicAmp");
  error.clear();
  if (!node.isValid() || block["type"].toString() != "nam")
    return {};
  auto settings = make(juce::JSON::parse(node["models"].toString()), node["manualAxis"].toString(),
                       static_cast<int>(block["activeModelId"]), error);
  if (settings.layout)
    for (int a = 0; a < capturegrid::numAxes; ++a) {
      const auto& value = node[capturegrid::ids[a]];
      if (settings.layout->grid.active[a] && unitValue(value))
        settings.position[a] = static_cast<float>(value);
    }
  return settings;
}

bool DynamicAmpSettings::matches(const juce::ValueTree& block) const {
  const auto node = block.getChildWithName("DynamicAmp");
  if (!layout)
    return !node.isValid();
  return node["models"].toString() == layout->json &&
         node["manualAxis"].toString() == layout->manualAxis;
}

bool DynamicAmpSettings::references(int modelId) const {
  if (layout)
    for (int i = 0; i < layout->grid.count; ++i)
      if (layout->id(i) == modelId)
        return true;
  return false;
}

juce::var DynamicAmpSettings::toVar(bool loading, const juce::String& error) const {
  juce::DynamicObject::Ptr state = new juce::DynamicObject();
  state->setProperty("enabled", layout != nullptr);
  state->setProperty("loading", loading);
  state->setProperty("error", error);
  if (layout) {
    state->setProperty("manualAxis", layout->manualAxis);
    state->setProperty("models", layout->models.clone());
    state->setProperty("rectangular", layout->grid.rectangular);
    juce::Array<juce::var> axes;
    for (int a = 0; a < capturegrid::numAxes; ++a) {
      if (!layout->grid.active[a])
        continue;
      juce::DynamicObject::Ptr axis = new juce::DynamicObject();
      axis->setProperty("id", capturegrid::ids[a]);
      axis->setProperty("label", capturegrid::labels[a]);
      axis->setProperty("min", layout->grid.low[a]);
      axis->setProperty("max", layout->grid.high[a]);
      axis->setProperty("value", position[a]);
      juce::Array<juce::var> stops;
      for (int i = 0; i < layout->grid.count; ++i)
        stops.add(layout->grid.position(i)[a]);
      axis->setProperty("stops", stops);
      axes.add(juce::var(axis.get()));
    }
    state->setProperty("axes", axes);
  }
  return state.get();
}

DynamicAmp::DynamicAmp(Engines extras, const DynamicAmpSettings& settings)
    : engines(std::move(extras)), count(settings.layout->grid.count) {
  polarity.fill(1.0f);
  for (auto& d : drives)
    d.setCurrentAndTargetValue(1.0f);
  const auto& grid = settings.layout->grid;
  measureDrive = grid.gainSweep() && settings.layout->models[0]["dynamicDrive"].isBool() &&
                 static_cast<bool>(settings.layout->models[0]["dynamicDrive"]);
  if (std::count(grid.active.begin(), grid.active.end(), true) == 1) {
    const auto axis = std::find(grid.active.begin(), grid.active.end(), true) - grid.active.begin();
    for (int i = 0; i < count; ++i) {
      sweepValues[i] = grid.values[i][axis];
      order[i] = i;
    }
    std::sort(order.begin(), order.begin() + count, [&](int a, int b) {
      return sweepValues[a] < sweepValues[b];
    });
  }
  setPosition(settings, true);
}

namespace {
// Compare the actual models, including any learned propagation delay. Training
// metadata describes the recording path before trimming, not residual shift.
// Exercise each phase with the same deterministic, band-limited noise. Remove
// DC so that offsets alone cannot pass the similarity check.
constexpr int probeLength = 4096;
using Response = std::array<float, probeLength>;

Response probe(NamEngine& engine, float drive) {
  const int factor = engine.getOversampleFactor();
  juce::AudioBuffer<float> buffer(1, probeLength * factor);
  juce::Random random(19233);
  float x = 0.0f;
  for (int n = 0; n < probeLength; ++n) {
    x += 0.6f * (drive * (random.nextFloat() - 0.5f) - x);
    std::fill_n(buffer.getWritePointer(0, n * factor), factor, x);
  }
  engine.process(buffer);
  Response response;
  double mean = 0;
  for (int n = 0; n < probeLength; ++n)
    mean += response[n] = buffer.getSample(0, n * factor);
  for (auto& sample : response)
    sample -= static_cast<float>(mean / probeLength);
  return response;
}

// Correct a global polarity reversal. Reject significant time offsets instead
// of shifting a capture and changing the block's timing relative to dry audio.
float relativePolarity(const Response& reference, const Response& response) {
  double zero = 0, peak = 0;
  for (int lag = -32; lag <= 32; ++lag) {
    double ab = 0, aa = 0, bb = 0;
    for (int n = 1024; n < probeLength - 32; ++n) {
      const double a = reference[n], b = response[n + lag];
      ab += a * b;
      aa += a * a;
      bb += b * b;
    }
    const double r = ab / std::sqrt(std::max(aa * bb, 1.0e-20));
    if (!std::isfinite(r))
      return 0;
    if (lag == 0)
      zero = r;
    peak = std::max(peak, std::abs(r));
  }
  // The maximum must occur at zero lag. Even a small offset between
  // closely related takes can produce deep notches in the blend.
  if (std::abs(zero) < 0.6 || std::abs(zero) < peak)
    return 0;
  return zero < 0.0 ? -1.0f : 1.0f;
}

// Repeat one waveform, doubling the input level every six periods.
// If the two networks differ by input drive, shifting by whole periods
// aligns their nonlinear responses, including the preceding input history.
// Measure on the loader, never from the player's signal.
constexpr int period = 256, steps = 32, maxShift = 12;
using Sweep = std::array<float, period * steps>;

void measure(NamEngine& engine, float sign, Sweep& result) {
  constexpr int lead = 25 * period;  // longer than the 6347-frame A2 history
  const int factor = engine.getOversampleFactor();
  juce::AudioBuffer<float> signal(1, (lead + period * steps) * factor);
  juce::Random random(19233);
  std::array<float, period> wave;
  float x = 0;
  for (auto& sample : wave)
    sample = (x += 0.6f * (random.nextFloat() - 0.5f - x));
  for (int n = -lead; n < period * steps; ++n) {
    const float gain = std::exp2((n - period * steps) / (6.0f * period));
    std::fill_n(signal.getWritePointer(0, (n + lead) * factor), factor, wave[(n + lead) % period] * gain);
  }
  engine.process(signal);
  for (int n = 0; n < period * steps; ++n)
    result[n] = sign * signal.getSample(0, (n + lead) * factor);
}

// Remove DC by first differencing and ignore overall output trim. Require
// a strong waveform match and a clear improvement over no shift. A purely
// linear gain change cannot identify where the saturation knee moved.
int driveShift(const Sweep& lower, const Sweep& higher) {
  double baseline = 0, best = 0;
  int shift = 0;
  // Check one more step so an improving curve beyond the supported
  // range cannot masquerade as a peak at its upper boundary.
  for (int k = 0; k <= maxShift + 1; ++k) {
    double aa = 0, bb = 0, ab = 0;
    for (int i = (maxShift + 1) * period + 1; i < period * steps; ++i) {
      const int j = i - k * period;
      const double a = lower[i] - lower[i - 1], b = higher[j] - higher[j - 1];
      aa += a * a;
      bb += b * b;
      ab += a * b;
    }
    const double r = ab / std::sqrt(std::max(aa * bb, 1.0e-20));
    if (!std::isfinite(r)) return 0;
    if (k == 0) baseline = r;
    if (r > best) {
      best = r;
      shift = k;
    }
  }
  const bool reliable = best > 0.995 && best - baseline > 0.001 && 1 - best < 0.25 * (1 - baseline);
  return reliable && shift <= maxShift ? shift : 0;
}
}  // namespace

juce::String DynamicAmp::validateAndPrepare(NamEngine& anchor, int blockSize) {
  // The card can switch tiers in place. Check both while the engines are
  // private to the loader, and require a consistent polarity correction.
  const double size = anchor.getSlimmableSize();
  worst = {};
  // Each interior point on a one-dial sweep can serve as a held-out
  // measurement. The existing probes feed every model the same signal, so
  // compare raw Blend only when the input calibrations agree.
  bool canCheck = count >= 3;
  for (int i = 1; i < count; ++i)
    if (sweepValues[order[i]] <= sweepValues[order[i - 1]])
      canCheck = false;
  for (const auto& engine : engines) {
    if (engine && (engine->hasInputLevel() != anchor.hasInputLevel() ||
                   (anchor.hasInputLevel() && std::abs(engine->getInputLevel() - anchor.getInputLevel()) > 0.01)))
      canCheck = false;
  }
  std::vector<Response> responses(static_cast<size_t>(count));
  const auto check = [&](float drive, bool first) -> juce::String {
    const auto reference = probe(anchor, drive);
    for (int i = 0; i < count; ++i) {
      if (!engines[i]) {
        if (canCheck) responses[i] = reference;
        continue;
      }
      auto& response = responses[i];
      response = probe(*engines[i], drive);
      const float sign = relativePolarity(reference, response);
      if (sign == 0 || (!first && sign != polarity[i]))
        return "Captures differ in timing or response. Choose aligned takes of the same amp.";
      polarity[i] = sign;
      if (sign < 0.0f)
        for (auto& sample : response)
          sample = -sample;
      // The anchor can have zero weight between two other captures.
      // Their corrected responses must agree without another sign flip.
      for (int j = 0; j < i; ++j)
        if (engines[j] && relativePolarity(responses[j], response) != 1.0f)
          return "Two captures conflict when blended. Choose aligned takes of the same amp.";
    }
    if (!canCheck) return {};
    for (int j = 1; j + 1 < count; ++j) {
      const int lo = order[j - 1], held = order[j], hi = order[j + 1];
      const double t = (sweepValues[held] - sweepValues[lo]) / (sweepValues[hi] - sweepValues[lo]);
      double error = 0, power = 0;
      for (int n = 1024; n < probeLength; ++n) {
        const double estimate = (1 - t) * responses[lo][n] + t * responses[hi][n];
        const double actual = responses[held][n];
        error += (estimate - actual) * (estimate - actual);
        power += actual * actual;
      }
      if (power > 1e-20 && std::isfinite(error) && std::isfinite(power)) {
        const double relative = std::sqrt(error / power);
        if (worst.setting < 0 || relative > worst.relativeError)
          worst = {sweepValues[held], relative};
      }
    }
    return {};
  };
  matched = false;
  offsets = {};
  for (int tier = 0; tier < 2; ++tier) {
    anchor.setSlimmableSize(tier);
    setSlimmableSize(tier);
    // Test quiet and driven inputs. Nonlinear captures can agree at one
    // level and change their response or polarity as the amp saturates.
    if (auto error = check(0.08f, tier == 0); error.isNotEmpty())
      return error;
    if (auto error = check(0.8f, false); error.isNotEmpty())
      return error;
  }
  if (measureDrive) {
    // Finish both polarity checks first. Changing tiers resets a container
    // but leaves the previous probe in the history of a fixed-size model.
    std::array<int, capturegrid::maxCaptures> shifts{};
    std::vector<Sweep> sweeps(2);
    for (int tier : {1, 0}) {
      if (tier == 0) {
        anchor.setSlimmableSize(0);
        setSlimmableSize(0);
      }
      for (int i = 0; i < count; ++i) {
        const int hi = order[i];
        auto& engine = engines[hi] ? *engines[hi] : anchor;
        measure(engine, polarity[hi], sweeps[i % 2]);
        if (i == 0) continue;
        const int lo = order[i - 1];
        auto& previous = engines[lo] ? *engines[lo] : anchor;
        if (engine.hasInputLevel() != previous.hasInputLevel() ||
            (engine.hasInputLevel() && std::abs(engine.getInputLevel() - previous.getInputLevel()) > 0.01))
          continue;
        const int shift = driveShift(sweeps[(i - 1) % 2], sweeps[i % 2]);
        if (tier == 1) shifts[i] = shift;
        else if (shift && shifts[i] && std::abs(shift - shifts[i]) <= 1) {
          offsets[lo][hi] = (shift + shifts[i]) / 12.0f;
          offsets[hi][lo] = -offsets[lo][hi];
          matched = true;
        }
      }
    }
  }
  // Reset every engine after probing, before any probe history can be heard.
  anchor.setSlimmableSize(size);
  setSlimmableSize(size);
  anchor.prepare(blockSize);
  prepare(blockSize, kChainBaseSampleRate * anchor.getOversampleFactor());
  if (measureDrive) {
    // A restored bank can start between captures, before a dial ever moves.
    capturegrid::Weights targets{};
    for (int i = 0; i < count; ++i)
      targets[i] = weights[i].getTargetValue();
    applyWeights(targets, true);
  }
  return {};
}

void DynamicAmp::prepare(int blockSize, double rate) {
  work.setSize(2, std::max(1, blockSize));
  sum.setSize(2, std::max(1, blockSize));
  for (int i = 0; i < count; ++i) {
    if (engines[i])
      engines[i]->prepare(blockSize);
    drives[i].reset(rate, 0.03);
    weights[i].reset(rate, 0.03);
    levels[i].reset(rate, 0.05);
    levels[i].setCurrentAndTargetValue(1.0f);
  }
}

void DynamicAmp::setSlimmableSize(double size) {
  for (auto& engine : engines)
    if (engine)
      engine->setSlimmableSize(size);
}

void DynamicAmp::setPosition(const DynamicAmpSettings& settings, bool snap) {
  applyWeights(settings.layout->grid.weights(settings.position), snap);
}

void DynamicAmp::applyWeights(const capturegrid::Weights& targets, bool snap) {
  for (int i = 0; i < count; ++i) {
    // All ramps start together, even when an existing target is unchanged
    // mid-drag. This keeps the sum of weights at unity throughout the move.
    weights[i].setCurrentAndTargetValue(snap ? targets[i] : weights[i].getCurrentValue());
    weights[i].setTargetValue(targets[i]);
    if (measureDrive) {
      float octaves = 0;
      for (int j = 0; j < count; ++j)
        octaves += offsets[i][j] * targets[j];
      // Each offset is bounded by the measured range (two octaves).
      // Taper the correction back to unity as the model leaves the mix.
      const float scale = std::exp2(octaves * std::min(1.0f, 8 * targets[i]));
      drives[i].setCurrentAndTargetValue(snap ? scale : drives[i].getCurrentValue());
      drives[i].setTargetValue(scale);
    }
  }
}

int DynamicAmp::warmupFrames() const {
  int frames = 0;
  for (const auto& engine : engines)
    if (engine)
      frames = std::max(frames, engine->getWarmupFrames());
  return frames;
}
