#include "DynamicAmp.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr int maxChannelName = 16, maxControlName = 12;

// Versions without channels reject this control name and play the original
// capture. They would otherwise blend captures from different channels.
constexpr const char* channelPrefix = "channels:";

bool unitValue(const juce::var& value) {
  return (value.isDouble() || value.isInt() || value.isInt64()) &&
         static_cast<double>(value) >= 0.0 && static_cast<double>(value) <= 1.0;
}
}  // namespace

DynamicAmpSettings DynamicAmpSettings::make(const juce::var& models, const juce::String& manualAxis,
                                            int activeModelId, juce::String& error) {
  if (!models.isArray() || models.size() < 2 || models.size() > capturegrid::maxCaptures)
    return parse(models, manualAxis, activeModelId, error);
  auto named = models.clone();
  if (auto* first = named[0].getDynamicObject()) {
    std::vector<std::string> names;
    for (const auto& model : *named.getArray())
      names.push_back(model["name"].toString().toStdString());
    const auto inferred = capturegrid::controlLabels(names);
    auto captions = first->getProperty("dynamicLabels");
    if (captions.isVoid())
      captions = juce::var(new juce::DynamicObject());
    if (auto* labels = captions.getDynamicObject()) {
      for (int a = 0; a < capturegrid::numAxes; ++a)
        if (!labels->hasProperty(capturegrid::ids[a]) && inferred[a] != capturegrid::labels[a])
          labels->setProperty(capturegrid::ids[a], juce::String::fromUTF8(inferred[a].c_str()));
      if (labels->getProperties().size() > 0)
        first->setProperty("dynamicLabels", captions);
    }
  }
  return parse(named, manualAxis, activeModelId, error);
}

DynamicAmpSettings DynamicAmpSettings::parse(const juce::var& models, const juce::String& manualAxis,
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
  // make() already detached the payload. read() owns its parsed JSON.
  layout->models = models;
  layout->manualAxis = manualAxis;
  std::vector<std::string> names, channels;
  std::vector<Capture> captures;
  bool split = false, measured = manualAxis == "custom";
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
    const auto& tag = model["dynamicChannel"];
    const auto channelName = tag.toString().trim();
    if (!(tag.isVoid() || tag.isString()) || channelName.length() > maxChannelName)
      return fail("Use 1 to 16 characters for each channel name.");
    split = split || channelName.isNotEmpty();
    channels.push_back(channelName.toStdString());
    Capture capture;
    capture.name = names.back();
    if (measured) {
      const auto& values = model["dynamicValues"];
      for (int a = 0; a < numAxes; ++a) {
        if (!values.hasProperty(ids[a]))
          continue;
        if (!unitValue(values[ids[a]]))
          return fail("Check the measured settings for each capture.");
        capture.values[a] = static_cast<float>(values[ids[a]]);
      }
    }
    captures.push_back(capture);
  }
  if (layout->anchor < 0)
    return fail("Include the current model in the selection.");

  const auto measure = [&](const Grid& grid) {
    if (!grid.valid())
      return;
    for (int i = 0; i < grid.count; ++i)
      captures[i].values = grid.values[i];
    measured = true;
  };
  if (!measured && manualAxis.isNotEmpty()) {
    int a = 0;
    while (a < numAxes && manualAxis != ids[a])
      ++a;
    if (a == numAxes || split)
      return fail("Unknown control.");
    measure(manual(models.size(), a));
  } else if (!measured && !split) {
    // A name that needs no pedal controls keeps its original reading, so a
    // saved "Fuzz 5 Gain 2" bank still restores as a Gain sweep.
    measure(infer(names, false));
  }
  auto& bank = layout->bank;
  bank = buildBank(captures, channels, measured);
  if (!bank.valid())
    return fail(bank.error);

  // Every bank shares one set of captions, kept on its first model.
  const auto& custom = layout->models[0]["dynamicLabels"];
  const auto* captions = custom.getDynamicObject();
  if (!custom.isVoid() && !captions)
    return fail("Check the knob names.");
  if (captions)
    for (const auto& entry : captions->getProperties())
      if (!entry.value.isString() ||
          std::none_of(ids.begin(), ids.end(), [&](const char* id) { return entry.name.toString() == id; }))
        return fail("Check the knob names.");
  for (int a = 0; a < numAxes; ++a) {
    auto& label = layout->labels[a];
    label = captions && captions->hasProperty(ids[a]) ? captions->getProperty(ids[a]).toString().trim()
                                                      : juce::String(capturegrid::labels[a]);
    if (label.isEmpty() || label.length() > maxControlName)
      return fail("Use 1 to 12 characters for each knob name.");
    for (int b = 0; b < a; ++b)
      if (label.equalsIgnoreCase(layout->labels[b]))
        return fail("Use a different name for each knob.");
  }

  layout->savedAxis = bank.groups > 1 ? channelPrefix + manualAxis : manualAxis;
  layout->json = juce::JSON::toString(layout->models, true);
  DynamicAmpSettings settings;
  settings.layout = layout;
  settings.channel = bank.groupFor(layout->anchor);
  // Each channel starts on a real capture: the current model or its first.
  for (int c = 0; c < bank.groups; ++c) {
    const auto& group = bank.channels[c];
    int start = 0;
    for (int i = 0; i < group.grid.count; ++i)
      if (group.rows[i] == layout->anchor)
        start = i;
    settings.positions[c] = group.grid.position(start);
  }
  return settings;
}

void DynamicAmpSettings::write(juce::ValueTree& block) const {
  if (!layout)
    return;
  juce::ValueTree node("DynamicAmp");
  node.setProperty("models", layout->json, nullptr);
  node.setProperty("manualAxis", layout->savedAxis, nullptr);
  // An ordinary bank keeps its dials on the node, where every version reads
  // them. A bank with channels adds one child per channel.
  const auto& bank = layout->bank;
  const bool split = bank.groups > 1;
  if (split)
    node.setProperty("channel", layout->channelName(channel), nullptr);
  for (int c = 0; c < bank.groups; ++c) {
    juce::ValueTree dials = split ? juce::ValueTree("Channel") : node;
    for (int a = 0; a < capturegrid::numAxes; ++a)
      if (bank.channels[c].grid.active[a])
        dials.setProperty(capturegrid::ids[a], positions[c][a], nullptr);
    if (split) {
      dials.setProperty("name", layout->channelName(c), nullptr);
      node.appendChild(dials, nullptr);
    }
  }
  block.appendChild(node, nullptr);
}

DynamicAmpSettings DynamicAmpSettings::read(const juce::ValueTree& block, juce::String& error) {
  const auto node = block.getChildWithName("DynamicAmp");
  error.clear();
  if (!node.isValid() || block["type"].toString() != "nam")
    return {};
  const auto saved = node["manualAxis"].toString();
  const bool split = saved.startsWith(channelPrefix);
  auto settings = parse(juce::JSON::parse(node["models"].toString()),
                        split ? saved.fromFirstOccurrenceOf(":", false, false) : saved,
                        static_cast<int>(block["activeModelId"]), error);
  if (!settings.layout)
    return settings;
  const auto& layout = *settings.layout;
  if (layout.savedAxis != saved) {
    error = "Check the channel name of each capture.";
    return {};
  }
  for (int c = 0; c < layout.bank.groups; ++c) {
    const auto name = layout.channelName(c);
    const auto dials = split ? node.getChildWithProperty("name", name) : node;
    for (int a = 0; a < capturegrid::numAxes; ++a) {
      const auto& value = dials[capturegrid::ids[a]];
      if (layout.bank.channels[c].grid.active[a] && unitValue(value))
        settings.positions[c][a] = static_cast<float>(value);
    }
    if (split && node["channel"].toString() == name)
      settings.channel = c;
  }
  return settings;
}

void DynamicAmpSettings::adopt(const DynamicAmpSettings& playing) {
  if (!playing.layout)
    return;
  const auto& from = playing.layout->bank;
  const auto& to = layout->bank;
  const int home = to.groupFor(layout->anchor);
  // Match channels by shared captures before names. Adding a capture and
  // renaming the channel together still identifies it unless it split or
  // merged. Never donate the same dials twice if an old name is reused.
  std::array<int, capturegrid::maxCaptures> sources;
  sources.fill(-1);
  std::array<bool, capturegrid::maxCaptures> used{};
  if (from.groups > 1 && to.groups > 1) {
    std::array<int, capturegrid::maxCaptures> destinations;
    destinations.fill(-1);
    auto remember = [](int& match, int group) {
      if (match == -1) match = group;
      else if (match != group) match = -2;  // ambiguous
    };
    for (int i = 0; i < to.count; ++i)
      for (int j = 0; j < from.count; ++j)
        if (layout->id(i) == playing.layout->id(j)) {
          const int c = to.groupFor(i), p = from.groupFor(j);
          remember(sources[c], p);
          remember(destinations[p], c);
        }
    for (int c = 0; c < to.groups; ++c) {
      const int p = sources[c];
      if (p >= 0 && destinations[p] == c) used[p] = true;
      else sources[c] = -1;
    }
  }
  for (int c = 0; c < to.groups; ++c)
    for (int p = 0; sources[c] < 0 && p < from.groups; ++p)
      if (!used[p] && capturegrid::detail::lower(from.channels[p].name) ==
                      capturegrid::detail::lower(to.channels[c].name)) {
        sources[c] = p;
        used[p] = true;
      }
  const int oldHome = from.groupFor(playing.layout->anchor);
  if (sources[home] < 0 && !used[oldHome]) sources[home] = oldHome;
  int selected = home;
  for (int c = 0; c < to.groups; ++c) {
    const int source = sources[c];
    if (source < 0)
      continue;
    for (int a = 0; a < capturegrid::numAxes; ++a)
      if (from.channels[source].grid.active[a] && to.channels[c].grid.active[a])
        positions[c][a] = playing.positions[source][a];
    if (source == playing.channel)
      selected = c;
  }
  channel = selected;
}

bool DynamicAmpSettings::matches(const juce::ValueTree& block) const {
  const auto node = block.getChildWithName("DynamicAmp");
  if (!layout)
    return !node.isValid();
  return node["models"].toString() == layout->json &&
         node["manualAxis"].toString() == layout->savedAxis;
}

bool DynamicAmpSettings::references(int modelId) const {
  if (layout)
    for (int i = 0; i < layout->bank.count; ++i)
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
    juce::Array<juce::var> channels;
    if (layout->bank.groups > 1)
      for (int c = 0; c < layout->bank.groups; ++c)
        channels.add(layout->channelName(c));
    state->setProperty("channels", channels);
    state->setProperty("channel", channel);
    // The dials and their stops belong to the selected channel alone.
    state->setProperty("rectangular", grid().rectangular);
    juce::Array<juce::var> axes;
    for (int a = 0; a < capturegrid::numAxes; ++a) {
      if (!grid().active[a])
        continue;
      juce::DynamicObject::Ptr axis = new juce::DynamicObject();
      axis->setProperty("id", capturegrid::ids[a]);
      axis->setProperty("label", layout->labels[a]);
      axis->setProperty("min", grid().low[a]);
      axis->setProperty("max", grid().high[a]);
      axis->setProperty("value", position()[a]);
      juce::Array<juce::var> stops;
      for (int i = 0; i < grid().count; ++i)
        stops.add(grid().position(i)[a]);
      axis->setProperty("stops", stops);
      axes.add(juce::var(axis.get()));
    }
    state->setProperty("axes", axes);
  }
  return state.get();
}

DynamicAmp::DynamicAmp(Engines extras, const DynamicAmpSettings& settings)
    : anchorRow(settings.layout->anchor), channelled(settings.layout->bank.groups > 1),
      engines(std::move(extras)), count(settings.layout->bank.count) {
  polarity.fill(1.0f);
  for (auto& d : drives)
    d.setCurrentAndTargetValue(1.0f);
  const auto& layout = *settings.layout;
  const auto& grid = layout.bank.channels[0].grid;
  const int home = layout.bank.groupFor(anchorRow);
  for (int i = 0; i < count; ++i) {
    const int c = layout.bank.groupFor(i);
    reference[i] = c == home ? anchorRow : layout.bank.channels[c].rows[0];
  }
  // Any control can use the Gain slot. A Fuzz or Sustain dial says nothing
  // about input drive, so measure just the ones labelled as drive.
  const auto& label = layout.labels[0];
  measureDrive = !channelled && grid.gainSweep() &&
                 (label.equalsIgnoreCase("Gain") || label.equalsIgnoreCase("Drive")) &&
                 layout.models[0]["dynamicDrive"].isBool() &&
                 static_cast<bool>(layout.models[0]["dynamicDrive"]);
  // The order stays unset with channels, which also turns off the blend check.
  if (!channelled && std::count(grid.active.begin(), grid.active.end(), true) == 1) {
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
  polarity.fill(1.0f);
  // Each interior point on a one-dial sweep can serve as a held-out
  // measurement. The existing probes feed every model the same signal, so
  // compare raw Blend only when the input calibrations agree.
  bool canCheck = !channelled && count >= 3;
  for (int i = 1; i < count; ++i)
    if (sweepValues[order[i]] <= sweepValues[order[i - 1]])
      canCheck = false;
  for (const auto& engine : engines) {
    if (engine && (engine->hasInputLevel() != anchor.hasInputLevel() ||
                   (anchor.hasInputLevel() && std::abs(engine->getInputLevel() - anchor.getInputLevel()) > 0.01)))
      canCheck = false;
  }
  std::vector<Response> responses(static_cast<size_t>(count));
  std::array<bool, capturegrid::maxCaptures> upright{}, reversed{};
  const auto check = [&](float drive, bool first) -> juce::String {
    for (int i = 0; i < count; ++i)
      responses[i] = probe(engines[i] ? *engines[i] : anchor, drive);
    for (int i = 0; i < count; ++i) {
      auto& response = responses[i];
      if (i == reference[i]) {
        if (!channelled)
          continue;
        // Nothing else compares a channel's first capture, so test it here.
        if (relativePolarity(response, response) == 0)
          return "A channel has no usable signal. Choose another capture.";
        // Clean and driven channels may barely correlate, and a dial never
        // holds a mix of the two. A weak match is therefore no error.
        const float sign = relativePolarity(responses[anchorRow], response);
        upright[i] = upright[i] || sign > 0;
        reversed[i] = reversed[i] || sign < 0;
        continue;
      }
      const float sign = relativePolarity(responses[reference[i]], response);
      if (sign == 0 || (!first && sign != polarity[i]))
        return "Captures differ in timing or response. Choose aligned takes of the same amp.";
      polarity[i] = sign;
      if (sign < 0.0f)
        for (auto& sample : response)
          sample = -sample;
      // The reference can have zero weight between two other captures.
      // Their corrected responses must agree without another sign flip.
      for (int j = 0; j < i; ++j)
        if (j != reference[j] && reference[j] == reference[i] &&
            relativePolarity(responses[j], response) != 1.0f)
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
  // Turn a whole channel over when a probe shows it reversed and none shows
  // the opposite. Without clear evidence it keeps its recorded polarity.
  for (int i = 0; i < count; ++i)
    if (reversed[reference[i]] && !upright[reference[i]])
      polarity[i] = -polarity[i];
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
    channelMix[i].reset(rate, 0.03);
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
  const auto& bank = settings.layout->bank;
  const auto targets = bank.weights(settings.channel, settings.position());
  if (!channelled) {
    applyWeights(targets, snap);
    return;
  }
  // Keep the channel crossfade independent of dial motion. A stream of
  // expression CCs must not restart the fade of an outgoing channel.
  const auto& group = bank.channels[settings.channel];
  if (snap || selectedChannel != settings.channel) {
    selectedChannel = settings.channel;
    for (int i = 0; i < count; ++i) {
      auto& mix = channelMix[i];
      const float target = reference[i] == reference[group.rows[0]] ? 1.f : 0.f;
      mix.setCurrentAndTargetValue(snap ? target : mix.getCurrentValue());
      mix.setTargetValue(target);
    }
  }
  for (int j = 0; j < group.grid.count; ++j) {
    const int i = group.rows[j];
    auto& w = weights[i];
    const bool silent = channelMix[i].getCurrentValue() == 0.f;
    w.setCurrentAndTargetValue(snap || silent ? targets[i] : w.getCurrentValue());
    w.setTargetValue(targets[i]);
  }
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
