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
      axes.add(juce::var(axis.get()));
    }
    state->setProperty("axes", axes);
  }
  return state.get();
}

DynamicAmp::DynamicAmp(Engines extras, const DynamicAmpSettings& settings)
    : engines(std::move(extras)), count(settings.layout->grid.count) {
  polarity.fill(1.0f);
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
}  // namespace

juce::String DynamicAmp::validateAndPrepare(NamEngine& anchor, int blockSize) {
  // The card can switch tiers in place. Check both while the engines are
  // private to the loader, and require a consistent polarity correction.
  const double size = anchor.getSlimmableSize();
  std::vector<Response> responses(static_cast<size_t>(count));
  const auto check = [&](float drive, bool first) -> juce::String {
    const auto reference = probe(anchor, drive);
    for (int i = 0; i < count; ++i) {
      if (!engines[i])
        continue;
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
    return {};
  };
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
  // Reset every engine after probing, before any probe history can be heard.
  anchor.setSlimmableSize(size);
  setSlimmableSize(size);
  anchor.prepare(blockSize);
  prepare(blockSize, kChainBaseSampleRate * anchor.getOversampleFactor());
  return {};
}

void DynamicAmp::prepare(int blockSize, double rate) {
  work.setSize(2, std::max(1, blockSize));
  sum.setSize(2, std::max(1, blockSize));
  for (int i = 0; i < count; ++i) {
    if (engines[i])
      engines[i]->prepare(blockSize);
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
  const auto targets = settings.layout->grid.weights(settings.position);
  for (int i = 0; i < count; ++i) {
    // All ramps start together, even when an existing target is unchanged
    // mid-drag. This keeps the sum of weights at unity throughout the move.
    weights[i].setCurrentAndTargetValue(snap ? targets[i] : weights[i].getCurrentValue());
    weights[i].setTargetValue(targets[i]);
  }
}

int DynamicAmp::warmupFrames() const {
  int frames = 0;
  for (const auto& engine : engines)
    if (engine)
      frames = std::max(frames, engine->getWarmupFrames());
  return frames;
}
