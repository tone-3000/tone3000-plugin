// The portable part of a live setlist. Slot numbers index the presets in
// one ZIP, never the current library or a host's program numbers.
#pragma once

#include <juce_core/juce_core.h>
#include <map>
#include <set>
#include <vector>

namespace t3k::setlists {

constexpr int kMaxLists = 64, kMaxSlots = 128, kMaxName = 64;

struct Slot {
  juce::String id, name;
};

struct List {
  juce::String name;
  bool programByPosition = false;
  std::vector<Slot> slots;
};

inline juce::Result read(const juce::var& data, std::vector<List>& lists,
                         const juce::StringArray* importedIds = nullptr) {
  const auto* array = data.getArray();
  if (!array || lists.size() + array->size() > kMaxLists)
    return juce::Result::fail("Invalid setlists or more than 64 setlists.");
  for (const auto& item : *array) {
    const auto* slots = item["slots"].getArray();
    const auto name = item["name"].toString().trim();
    if (!item["name"].isString() || name.isEmpty() || name.length() > kMaxName ||
        !slots || slots->size() > kMaxSlots ||
        (item.hasProperty("programByPosition") && !item["programByPosition"].isBool()))
      return juce::Result::fail("Invalid setlist. Check the backup and app version.");
    List list{name, static_cast<bool>(item["programByPosition"]), {}};
    for (const auto& slot : *slots) {
      if (importedIds != nullptr) {
        // Preserve a deleted position without ever binding it to a local
        // preset of the same name or changing the next switch number.
        if (slot["missing"].isString()) {
          list.slots.push_back({{}, slot["missing"].toString()});
          continue;
        }
        if (!slot.isInt() || !juce::isPositiveAndBelow(static_cast<int>(slot), importedIds->size()))
          return juce::Result::fail("A setlist refers to a missing preset.");
        list.slots.push_back({(*importedIds)[static_cast<int>(slot)], {}});
      } else {
        const auto id = slot["id"].toString();
        if (!slot["id"].isString() || id.isEmpty() || !slot["name"].isString())
          return juce::Result::fail("A setlist position is invalid.");
        list.slots.push_back({id, slot["name"].toString()});
      }
    }
    lists.push_back(std::move(list));
  }
  return juce::Result::ok();
}

inline juce::var makeList(const juce::String& name, const juce::Array<juce::var>& slots, bool byPosition) {
  auto* item = new juce::DynamicObject();
  item->setProperty("name", name);
  item->setProperty("slots", slots);
  if (byPosition) item->setProperty("programByPosition", true);
  return juce::var(item);
}

inline juce::var encode(const std::vector<List>& lists, const std::map<juce::String, int>& positions,
                        juce::StringArray& warnings) {
  juce::Array<juce::var> out;
  for (const auto& list : lists) {
    juce::Array<juce::var> slots;
    for (const auto& slot : list.slots) {
      if (const auto pos = positions.find(slot.id); pos != positions.end()) {
        slots.add(pos->second);
      } else {
        warnings.add("Missing preset in " + list.name + " at position " + juce::String(slots.size() + 1));
        auto* missing = new juce::DynamicObject();
        missing->setProperty("missing", slot.name);
        slots.add(juce::var(missing));
      }
    }
    out.add(makeList(list.name, slots, list.programByPosition));
  }
  return out;
}

// Preserve the original objects (including fields a newer Live editor may
// have added). Only new entries are built from the imported presets.
inline juce::Result append(juce::var& current, const std::vector<List>& added,
                           const std::map<juce::String, juce::String>& names) {
  std::vector<List> existing;
  if (auto result = read(current, existing); result.failed()) return result;
  if (existing.size() + added.size() > kMaxLists)
    return juce::Result::fail("Not enough room for the imported setlists. The limit is 64.");
  juce::StringArray used{"All presets"};
  for (const auto& list : existing) used.add(list.name);
  for (const auto& list : added) {
    auto title = list.name;
    for (int n = 2; used.contains(title, true); ++n) {
      const auto suffix = " (" + juce::String(n) + ")";
      title = list.name.substring(0, kMaxName - suffix.length()).trimEnd() + suffix;
    }
    used.add(title);
    juce::Array<juce::var> slots;
    for (const auto& position : list.slots) {
      const auto it = names.find(position.id);
      if (position.id.isNotEmpty() && it == names.end()) return juce::Result::fail("Missing imported preset.");
      auto* slot = new juce::DynamicObject();
      slot->setProperty("id", position.id.isEmpty() ? "user:" + juce::Uuid().toString() : position.id);
      slot->setProperty("name", it == names.end() ? position.name : it->second);
      slots.add(juce::var(slot));
    }
    current.append(makeList(title, slots, list.programByPosition));
  }
  return juce::Result::ok();
}
}  // namespace t3k::setlists
