#pragma once

#include "CaptureGrid.h"

namespace capturegrid {

// A channel is a choice, not another interpolation axis. Its grid indexes
// just its own captures. rows maps these back to the original engine order.
struct Channel {
  std::string name;
  Grid grid;
  std::array<int, maxCaptures> rows{};
};

struct Bank {
  std::array<Channel, maxCaptures> channels;
  int count = 0, groups = 0;
  const char* error = "Choose two to six captures.";

  bool valid() const noexcept { return !*error; }

  int groupFor(int row) const noexcept {
    for (int c = 0; c < groups; ++c) {
      const auto& channel = channels[c];
      for (int i = 0; i < channel.grid.count; ++i)
        if (channel.rows[i] == row) return c;
    }
    return -1;
  }

  Weights weights(int group, const Settings& position) const noexcept {
    Weights result{};
    if (!valid() || group < 0 || group >= groups) return result;
    const auto& channel = channels[group];
    if (channel.grid.count == 1) {
      result[channel.rows[0]] = 1.0f;
    } else {
      const auto local = channel.grid.weights(position);
      for (int i = 0; i < channel.grid.count; ++i)
        result[channel.rows[i]] = local[i];
    }
    return result;
  }
};

namespace detail {
inline std::string lower(std::string text) {
  for (auto& ch : text)
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  return text;
}

struct ChannelTag {
  std::string rig, name;
};

// Strip exactly one unambiguous channel token. Keep the cabinet, microphone,
// model number and every other part of the identity used for auto-selection.
inline ChannelTag channelTag(const std::string& family) {
  ChannelTag result;
  for (size_t i = 0; i < family.size();) {
    const auto end = family.find(' ', i);
    auto token = family.substr(i, end - i);
    i = end == std::string::npos ? family.size() : end + 1;
    std::string tag;
    if (token == "clean" || token == "crunch" || token == "dirty" || token == "lead" ||
        token == "rhythm" || token == "overdrive") {
      tag = token;
      tag[0] -= 'a' - 'A';
    } else if (token == "ch" || token == "channel") {
      const auto next = family.find(' ', i);
      const auto suffix = family.substr(i, next - i);
      if (suffix.size() == 1 && (digit(suffix[0]) || letter(suffix[0]))) {
        tag = "Ch " + suffix;
        i = next == std::string::npos ? family.size() : next + 1;
      }
    } else if (token.size() == 3 && token.starts_with("ch") && digit(token[2])) {
      tag = "Ch " + token.substr(2);
    }
    if (!tag.empty()) {
      if (!result.name.empty()) return {family, {}};
      result.name = tag;
    } else {
      if (!result.rig.empty()) result.rig += ' ';
      result.rig += token;
    }
  }
  return result;
}
}  // namespace detail

inline std::string channelName(const std::string& name) {
  return detail::channelTag(detect(name).family).name;
}

inline std::array<std::string, numAxes> controlLabels(const std::vector<std::string>& names) {
  std::array<std::string, numAxes> result;
  std::copy(labels.begin(), labels.end(), result.begin());
  for (const auto& name : names) {
    const auto d = detect(name);
    if (!d.ambiguous)
      for (int a = 0; a < numAxes; ++a)
        if (d.values[a] >= 0) result[a] = d.captions[a];
  }
  return result;
}

inline Bank buildBank(const std::vector<Capture>& captures, const std::vector<std::string>& channels,
                      bool manual) {
  Bank bank;
  if (captures.size() < 2 || captures.size() > maxCaptures || channels.size() != captures.size())
    return bank;
  bank.count = static_cast<int>(captures.size());
  const bool split = !channels.front().empty();
  std::array<Detected, maxCaptures> detected;
  std::string rig;
  for (int i = 0; i < bank.count; ++i) {
    bank.error = "Give each capture a channel name.";
    if (channels[i].empty() == split) return bank;
    int group = 0;
    while (group < bank.groups && detail::lower(bank.channels[group].name) != detail::lower(channels[i]))
      ++group;
    auto& ch = bank.channels[group];
    if (group == bank.groups) {
      ch.name = channels[i];
      ++bank.groups;
    }
    if (split && !manual) {
      detected[i] = detect(captures[i].name);
      bank.error = "Ambiguous label or scale. Enter the settings manually.";
      if (detected[i].ambiguous) return bank;
      const auto tag = detail::channelTag(detected[i].family);
      if (i == 0) rig = tag.rig;
      bank.error = "Choose the same device, cabinet and recording setup.";
      if (tag.rig != rig) return bank;
      bank.error = "Check the channel names or enter the panel settings manually.";
      for (int j = 0; j < i; ++j) {
        const bool same = tag.name == detail::channelTag(detected[j].family).name;
        if (same != (bank.groupFor(j) == group) || !compatibleLabels(detected[i], detected[j]))
          return bank;
      }
    }
    ch.rows[ch.grid.count++] = i;
  }
  bank.error = "Use two different channels or turn Channels off.";
  if (split && bank.groups == 1) return bank;

  for (int c = 0; c < bank.groups; ++c) {
    auto& ch = bank.channels[c];
    if (ch.grid.count == 1) {
      ch.grid.rectangular = true;
      ch.grid.error = "";
      const auto row = ch.rows[0];
      ch.grid.values[0] = manual ? captures[row].values : detected[row].values;
      bank.error = "Check capture values and their scales.";
      for (float v : ch.grid.values[0])
        if (v != -1.0f && !(v >= 0 && v <= 1)) return bank;
      continue;
    }
    std::vector<Capture> rows;
    std::vector<std::string> names;
    for (int i = 0; i < ch.grid.count; ++i) {
      rows.push_back(captures[ch.rows[i]]);
      names.push_back(rows.back().name);
    }
    ch.grid = manual ? build(rows) : infer(names);
    if (!ch.grid.valid()) {
      bank.error = ch.grid.error;
      return bank;
    }
  }
  bank.error = "";
  return bank;
}

// Reserve a slot per channel before filling the remaining slots with
// compatible dial positions. Always keep the currently playing capture.
inline std::vector<int> selectChannels(const std::vector<std::string>& names, int anchor) {
  if (anchor < 0 || static_cast<size_t>(anchor) >= names.size()) return {};
  const auto current = detect(names[anchor]);
  const auto first = detail::channelTag(current.family);
  if (current.ambiguous || first.name.empty()) return {};
  std::vector<int> selected{anchor};
  std::vector<Detected> chosen{current};
  for (size_t i = 0; i < names.size() && selected.size() < maxCaptures; ++i) {
    const auto d = detect(names[i]);
    const auto tag = detail::channelTag(d.family);
    if (d.ambiguous || tag.rig != first.rig || tag.name.empty()) continue;
    if (std::any_of(chosen.begin(), chosen.end(), [&](const Detected& other) {
          return detail::channelTag(other.family).name == tag.name || !compatibleLabels(other, d);
        })) continue;
    selected.push_back(static_cast<int>(i));
    chosen.push_back(d);
  }
  if (selected.size() < 2) return {};
  if (selected.size() == maxCaptures) return selected;
  // Give every channel a second setting before adding a third to any.
  // Reuse the ordinary sweep's farthest-first order for wide dial ranges.
  std::vector<std::vector<int>> sweeps;
  for (int i : selected) sweeps.push_back(select(names, i, false));
  for (size_t row = 1; row < maxCaptures; ++row)
    for (const auto& sweep : sweeps)
      if (selected.size() < maxCaptures && row < sweep.size()) selected.push_back(sweep[row]);
  return selected;
}

}  // namespace capturegrid
