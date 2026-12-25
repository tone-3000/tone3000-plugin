#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace capturegrid {

// Keep these in sync with the serialized knob order. A value is the fraction
// of full dial travel. A position is the fraction of the *captured* range.
inline constexpr int maxCaptures = 6;
inline constexpr int numAxes = 7;
inline constexpr std::array<const char*, numAxes> ids{
    "gain", "bass", "mid", "treble", "presence", "depth", "master"};
inline constexpr std::array<const char*, numAxes> labels{
    "Gain", "Bass", "Mid", "Treble", "Presence", "Depth", "Master"};
using Settings = std::array<float, numAxes>;
using Weights = std::array<float, maxCaptures>;

constexpr Settings unknown() noexcept {
  Settings values;
  values.fill(-1.0f);
  return values;
}

struct Capture {
  std::string name;
  Settings values = unknown();
};

struct Detected {
  std::string family;
  Settings values = unknown();
  bool ambiguous = false;
  std::array<const char*, numAxes> captions = labels;
};

struct Grid {
  int count = 0;
  const char* error = "Choose two to six captures.";
  bool rectangular = false;
  std::array<bool, numAxes> active{};
  Settings low = unknown(), high = unknown();
  std::array<Settings, maxCaptures> values{};

  bool valid() const noexcept { return count >= 2 && count <= maxCaptures && !*error; }

  bool gainSweep() const noexcept {
    return valid() && active[0] && std::count(active.begin(), active.end(), true) == 1;
  }

  Settings position(int i) const noexcept {
    return i >= 0 && i < count && i < maxCaptures ? positions[i] : Settings{};
  }

  // Only this calculation and position() are needed on the audio thread.
  // The models always stay in input order, including for descending sweeps.
  Weights weights(const Settings& position) const noexcept {
    Weights result{};
    if (!valid())
      return result;
    Settings x{};
    for (int a = 0; a < numAxes; ++a)
      x[a] = std::isfinite(position[a]) ? std::clamp(position[a], 0.0f, 1.0f) : positions[0][a];

    if (rectangular) {
      // Product of linear hats. Only adjacent captures contribute, even on
      // an irregularly spaced sweep. The hats sum to one on each axis.
      for (int i = 0; i < count; ++i) {
        float w = 1.0f;
        for (int a = 0; a < numAxes; ++a) {
          const float p = positions[i][a];
          if (!active[a] || p == x[a])
            continue;
          const float edge = x[a] < p ? previous[i][a] : next[i][a];
          w *= std::max(0.0f, (x[a] - edge) / (p - edge));
        }
        result[i] = w;
      }
      return result;
    }

    // Missing corners or linked controls: Shepard interpolation on the
    // actual points. No changing nearest-neighbour subset (a discontinuity).
    // A hit is the continuous limit. Double handles even tiny float deltas.
    std::array<double, maxCaptures> inverse{};
    double total = 0.0;
    for (int i = 0; i < count; ++i) {
      double squared = 0.0;
      for (int a = 0; a < numAxes; ++a) {
        if (active[a]) {
          const double delta = static_cast<double>(x[a]) - positions[i][a];
          squared += delta * delta;
        }
      }
      if (squared == 0.0) {
        result[i] = 1.0f;
        return result;
      }
      inverse[i] = 1.0 / squared;
      total += inverse[i];
    }
    for (int i = 0; i < count; ++i)
      result[i] = static_cast<float>(inverse[i] / total);
    return result;
  }

private:
  friend Grid build(const std::vector<Capture>& captures);
  std::array<Settings, maxCaptures> positions{}, previous{}, next{};
};

// Guide a new measurement without changing the map. Only one dial moves
// from an existing take. Prefer a dial that has never been measured alone,
// then a missing combination, then the midpoint of the widest interval.
struct NextCapture {
  int row = -1, axis = -1;
  float value = 0;
  bool linked = false;
};

inline NextCapture suggest(const Grid& grid) {
  NextCapture best;
  if (!grid.valid()) return best;
  float widest = 0;
  for (int a = 0; a < numAxes; ++a) {
    if (!grid.active[a]) continue;
    if (!grid.rectangular) {
      NextCapture gap;
      bool isolated = false;
      for (int i = 0; i < grid.count; ++i) {
        auto target = grid.values[i];
        for (int j = 0; j < grid.count; ++j) {
          target[a] = grid.values[j][a];
          if (target[a] == grid.values[i][a]) continue;
          const auto end = grid.values.begin() + grid.count;
          if (std::find(grid.values.begin(), end, target) != end)
            isolated = true;
          else if (gap.row < 0)
            gap = {i, a, target[a]};
        }
      }
      if (!isolated) {
        gap.linked = true;
        return gap;
      }
      if (best.row < 0) best = gap;
      continue;
    }
    for (int i = 0; i < grid.count; ++i) {
      const auto lo = grid.values[i][a];
      auto hi = grid.high[a];
      for (int j = 0; j < grid.count; ++j)
        if (grid.values[j][a] > lo) hi = std::min(hi, grid.values[j][a]);
      // The setup table shows three decimal places on a 0..10 dial.
      const float mid = std::round((lo + hi) * 5000.0f) / 10000.0f;
      if (hi - lo > widest && mid > lo && mid < hi) {
        widest = hi - lo;
        best = {i, a, mid};
      }
    }
  }
  return best;
}

inline Grid invalid(const char* reason) {
  Grid grid;
  grid.error = reason;
  return grid;
}

// Explicit maps are user-authored. Only infer() and select() interpret
// filenames. An absent axis must be absent everywhere, never guessed.
inline Grid build(const std::vector<Capture>& captures) {
  Grid grid;
  if (captures.size() < 2 || captures.size() > maxCaptures)
    return grid;
  grid.count = static_cast<int>(captures.size());
  for (int i = 0; i < grid.count; ++i)
    grid.values[i] = captures[i].values;

  int corners = 1;
  for (int a = 0; a < numAxes; ++a) {
    float lo = grid.values[0][a], hi = lo;
    for (int i = 0; i < grid.count; ++i) {
      const float v = grid.values[i][a];
      if ((v == -1.0f) != (lo == -1.0f))
        return invalid("Use the same control labels on every capture.");
      if (v != -1.0f && !(v >= 0.0f && v <= 1.0f))
        return invalid("Check capture values and their scales.");
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
    grid.low[a] = lo;
    grid.high[a] = hi;
    if (lo == hi)
      continue;

    grid.active[a] = true;
    int levels = 0;
    for (int i = 0; i < grid.count; ++i) {
      const float p = (grid.values[i][a] - lo) / (hi - lo);
      grid.positions[i][a] = p;
      float left = 0.0f, right = 1.0f;
      bool first = true;
      for (int j = 0; j < grid.count; ++j) {
        const float q = (grid.values[j][a] - lo) / (hi - lo);
        if (q < p)
          left = std::max(left, q);
        else if (q > p)
          right = std::min(right, q);
        else if (j < i)
          first = false;
      }
      grid.previous[i][a] = left;
      grid.next[i][a] = right;
      if (first)
        ++levels;
    }
    corners *= levels;
  }
  if (corners == 1)
    return invalid("Label at least one control that changes between captures.");
  for (int i = 1; i < grid.count; ++i)
    for (int j = 0; j < i; ++j)
      if (grid.positions[i] == grid.positions[j])
        return invalid("Two captures have the same settings.");
  grid.rectangular = corners == grid.count;
  grid.error = "";
  return grid;
}

// An explicit low-to-high mapping for packs whose names give no dial values.
inline Grid manual(int count, int axis) {
  if (count < 2 || count > maxCaptures)
    return {};
  if (axis < 0 || axis >= numAxes)
    return invalid("Choose a control.");
  std::vector<Capture> captures(count);
  for (int i = 0; i < count; ++i)
    captures[i].values[axis] = static_cast<float>(i) / static_cast<float>(count - 1);
  return build(captures);
}

namespace detail {

// Panel names share the seven existing automation slots. A slot collision
// (e.g. Bass AND Tone) is ambiguous, never a request to merge two controls.
struct DialName {
  std::string_view key;
  int axis;
  const char* label;
};
inline constexpr DialName panelNames[] = {
    {"drive", 0, "Drive"}, {"fuzz", 0, "Fuzz"}, {"dist", 0, "Distortion"},
    {"distortion", 0, "Distortion"}, {"sustain", 0, "Sustain"},
    {"tone", 1, "Tone"}, {"filter", 2, "Filter"}, {"blend", 3, "Blend"},
    {"mix", 3, "Mix"}, {"attack", 4, "Attack"}, {"bias", 5, "Bias"},
    {"level", 6, "Level"}, {"vol", 6, "Volume"}, {"volume", 6, "Volume"}};

inline int axisFor(std::string_view key, const char*& caption, bool pedals) {
  for (const auto& dial : panelNames)
    if (key == dial.key && (pedals || key == "drive")) {
      caption = dial.label;
      return dial.axis;
    }
  if (key == "middle" || key == "mids" || key == "midrange")
    key = "mid";
  if (key == "pres")
    key = "presence";
  if (key == "resonance")
    key = "depth";
  if (key == "mv" || key == "mastervolume")
    key = "master";
  for (int a = 0; a < numAxes; ++a)
    if (key == ids[a])
      return a;
  return -1;
}

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool letter(char c) { return c >= 'a' && c <= 'z'; }
inline bool space(char c) { return c == ' ' || c == '_' || c == '\t'; }

// Locale independent. Plain settings are panel markings 0..10. Scaling by
// the biggest number in a pack would turn partial sweeps into full sweeps.
inline float readDial(const std::string& s, std::size_t& pos) {
  double number = 0.0;
  while (digit(s[pos])) {
    number = number * 10.0 + (s[pos++] - '0');
    if (number > 100.0)
      return -1.0f;
  }
  if ((s[pos] == '.' || s[pos] == ',') && digit(s[pos + 1])) {
    ++pos;
    double scale = 0.1;
    while (digit(s[pos])) {
      number += scale * (s[pos++] - '0');
      scale *= 0.1;
    }
  }
  std::size_t suffix = pos;
  while (space(s[suffix]))
    ++suffix;
  double full = 10.0;
  if (s[suffix] == '%') {
    full = 100.0;
    pos = suffix + 1;
  } else if (s[suffix] == '/') {
    if (s.compare(suffix, 4, "/100") == 0) {
      full = 100.0;
      pos = suffix + 4;
    } else if (s.compare(suffix, 3, "/10") == 0) {
      pos = suffix + 3;
    } else {
      return -1.0f;
    }
  }
  // Exclude engineering units, clock positions, ranges, and glued suffixes.
  if (number > full || s[pos] == ':' || s[pos] == '.' || s[pos] == '/' || s[pos] == '%' ||
      digit(s[pos]) || letter(s[pos]) || (s[pos] == ',' && digit(s[pos + 1])))
    return -1.0f;
  std::size_t end = pos;
  while (space(s[end]))
    ++end;
  if (s[end] == '-') {
    ++end;
    while (space(s[end]))
      ++end;
    if (digit(s[end]))
      return -1.0f;
  }
  const std::size_t start = end;
  while (letter(s[end]))
    ++end;
  const auto unit = std::string_view(s).substr(start, end - start);
  if (unit.starts_with("db") || unit == "hz" || unit == "khz" || unit == "lufs" ||
      unit == "oclock" || unit == "o" || unit == "watts" || unit == "w")
    return -1.0f;
  return static_cast<float>(number / full);
}

}  // namespace detail

// Names are scoped to one tone/pack. Strip just the explicit settings and
// extension. Keep model numbers, channel, cabinet, mic and other qualifiers
// in the identity. Single letters like M1 or B2 can equally well be mic IDs.
inline Detected parseName(const std::string& name, bool pedals) {
  Detected result;
  std::string s = name;
  for (char& c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  if (s.ends_with(".nam"))
    s.resize(s.size() - 4);
  for (std::size_t i = 0; i < s.size();) {
    if (detail::space(s[i]) || s[i] == ',' || s[i] == ';') {
      ++i;
      continue;
    }
    const std::size_t start = i;
    while (detail::letter(s[i]))
      ++i;
    const auto key = std::string_view(s).substr(start, i - start);
    const char* caption = nullptr;
    // Keep a brand such as Tone3000 as part of the rig's identity.
    const bool modelNumber = key == "tone" && s.size() >= i + 4 &&
                             std::all_of(s.begin() + i, s.begin() + i + 4, detail::digit);
    const int axis = modelNumber ? -1 : detail::axisFor(key, caption, pedals);
    if (axis >= 0) {
      std::size_t p = i;
      while (detail::space(s[p]))
        ++p;
      if (key == "master" && s.compare(p, 6, "volume") == 0) {
        p += 6;
        while (detail::space(s[p]))
          ++p;
      }
      const bool assignment = s[p] == '=' || s[p] == ':';
      if (assignment) {
        ++p;
        while (detail::space(s[p]))
          ++p;
      }
      if (detail::digit(s[p]) || (s[p] == '.' && detail::digit(s[p + 1]))) {
        const float value = detail::readDial(s, p);
        if (value < 0.0f || result.values[axis] >= 0.0f) {
          result.ambiguous = true;
          return result;
        }
        result.values[axis] = value;
        if (caption)
          result.captions[axis] = caption;
        i = p;
        continue;
      }
      if (assignment || ((s[p] == '-' || s[p] == '+') && detail::digit(s[p + 1]))) {
        result.ambiguous = true;
        return result;
      }
    }
    // Keep an unrecognized alphanumeric token intact (e.g. "5150Gain3").
    while (detail::digit(s[i]) || detail::letter(s[i]))
      ++i;
    if (i == start) {
      ++i;
      // Avoid inserting spaces between UTF-8 continuation bytes.
      while ((static_cast<unsigned char>(s[i]) & 0xc0) == 0x80)
        ++i;
    }
    if (!result.family.empty())
      result.family += ' ';
    result.family.append(s, start, i - start);
  }
  return result;
}

inline Detected detect(const std::string& name, bool pedals = true) {
  auto result = parseName(name, pedals);
  if (pedals && result.ambiguous) {
    // In older packs "Mix 57" or "Fuzz 5" can be part of the model name.
    // Retain it in the identity when the amp-only reading yields a dial.
    auto amp = parseName(name, false);
    if (!amp.ambiguous && amp.values != unknown()) return amp;
  }
  return result;
}

inline bool compatibleLabels(const Detected& left, const Detected& right) {
  for (int a = 0; a < numAxes; ++a) {
    if (left.values[a] < 0 || right.values[a] < 0) continue;
    const std::string_view x = left.captions[a], y = right.captions[a];
    if (x != y && !(a == 0 && (x == "Gain" || x == "Drive") && (y == "Gain" || y == "Drive")))
      return false;
  }
  return true;
}

inline Grid infer(const std::vector<std::string>& names, bool pedals = true) {
  if (names.size() < 2 || names.size() > maxCaptures)
    return {};
  std::vector<Capture> captures;
  Detected first;
  for (const auto& name : names) {
    const auto d = detect(name, pedals);
    if (d.ambiguous)
      return invalid("Ambiguous label or scale. Enter the settings manually.");
    if (captures.empty())
      first = d;
    if (d.family != first.family)
      return invalid("Choose the same amp, channel and recording setup.");
    if (!compatibleLabels(first, d))
      return invalid("Use matching controls or enter the panel settings manually.");
    captures.push_back({name, d.values});
  }
  return build(captures);
}

// Start with the selected model. Prefer widely separated points over simply
// taking the first six (often all low gain). Normalize distances per sweep.
inline std::vector<int> select(const std::vector<std::string>& names, int current, bool sortRows = true) {
  if (current < 0 || static_cast<std::size_t>(current) >= names.size())
    return {};
  const auto anchor = detect(names[current]);
  if (anchor.ambiguous || anchor.values == unknown())
    return {};
  struct Candidate {
    int index;
    Settings values;
    float nearest = numAxes + 1.0f;
  };
  Settings low = anchor.values, high = anchor.values;
  std::vector<Candidate> candidates;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i == static_cast<std::size_t>(current))
      continue;
    const auto d = detect(names[i]);
    if (d.ambiguous || d.family != anchor.family || d.values == anchor.values || !compatibleLabels(anchor, d))
      continue;
    bool compatible = true;
    for (int a = 0; a < numAxes; ++a)
      compatible &= (d.values[a] < 0.0f) == (anchor.values[a] < 0.0f);
    if (compatible) {
      candidates.push_back({static_cast<int>(i), d.values});
      for (int a = 0; a < numAxes; ++a) {
        low[a] = std::min(low[a], d.values[a]);
        high[a] = std::max(high[a], d.values[a]);
      }
    }
  }
  std::vector<int> selected{current};
  Settings last = anchor.values;
  while (selected.size() < maxCaptures) {
    const Candidate* farthest = nullptr;
    for (auto& c : candidates) {
      float distance = 0.0f;
      for (int a = 0; a < numAxes; ++a)
        if (low[a] != high[a]) {
          const float delta = (c.values[a] - last[a]) / (high[a] - low[a]);
          distance += delta * delta;
        }
      c.nearest = std::min(c.nearest, distance);
      if (c.nearest > 0.0f && (!farthest || c.nearest > farthest->nearest))
        farthest = &c;
    }
    if (!farthest)
      break;
    selected.push_back(farthest->index);
    last = farthest->values;
  }
  if (selected.size() < 2)
    return {};
  if (sortRows) std::sort(selected.begin(), selected.end());
  return selected;
}

}  // namespace capturegrid
