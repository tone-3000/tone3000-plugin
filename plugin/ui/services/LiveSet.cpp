#include "LiveSet.h"

#include <algorithm>
#include <map>

namespace t3k::ui {
namespace {
constexpr auto kSets = "t3k.live.setlists";
constexpr auto kSelected = "t3k.live.selected";
// Bound the number of menu items and the preferences document.
constexpr int kMaxSets = 64, kMaxSlots = 128, kMaxName = 64;

juce::String activeId(const ChainStore& chain) {
  const auto& preset = chain.state().preset;
  return preset ? preset->id : juce::String();
}
}  // namespace

LiveSet::LiveSet(Backend& backend, ChainStore& chain, PresetStore& presets, UiPrefs& prefs)
    : backend_(backend), chain_(chain), prefs_(prefs) {
  prefs.sync();
  presets.refresh();
  std::map<juce::String, juce::String> names;
  for (const auto& p : presets.presets()) {
    lists_.front().slots.push_back({p.id, p.name});
    names.emplace(p.id, p.name);
  }

  const auto data = prefs.getJson(kSets);
  const auto selected = prefs.get(kSelected);
  if (const auto* sets = data.getArray()) {
    for (const auto& set : *sets) {
      if (lists_.size() > kMaxSets) break;
      const auto* slots = set["slots"].getArray();
      const auto name = set["name"].toString().trim();
      if (!slots || name.isEmpty() || name.length() > kMaxName) continue;
      List list{name, {}};
      for (const auto& slot : *slots) {
        if (list.slots.size() >= kMaxSlots) break;
        const auto id = slot["id"].toString();
        if (id.isEmpty()) continue;
        // A missing file keeps its place and its last known name.
        const auto it = names.find(id);
        list.slots.push_back({id, it == names.end() ? slot["name"].toString() : it->second});
      }
      if (name == selected) selected_ = static_cast<int>(lists_.size());
      lists_.push_back(std::move(list));
    }
  }

  chain_.addListener(this);
  backend_.setLiveStep([this](int delta) { step(delta); });
  reset();
}

LiveSet::~LiveSet() {
  chain_.removeListener(this);
  backend_.setLiveStep({});
  backend_.prepareLivePreset({}, {});
}

void LiveSet::save() {
  juce::Array<juce::var> sets;
  for (size_t i = 1; i < lists_.size(); ++i) {
    const auto& list = lists_[i];
    juce::Array<juce::var> slots;
    for (const auto& p : list.slots) {
      auto* slot = new juce::DynamicObject();
      slot->setProperty("id", p.id);
      slot->setProperty("name", p.name);
      slots.add(juce::var(slot));
    }
    auto* set = new juce::DynamicObject();
    set->setProperty("name", list.name);
    set->setProperty("slots", slots);
    sets.add(juce::var(set));
  }
  prefs_.setJson(kSets, sets);
  select(selected_);
}

void LiveSet::select(int list) {
  if (list < 0 || list >= static_cast<int>(lists_.size())) return;
  selected_ = list;
  prefs_.set(kSelected, lists_[list].name);
  reset();
}

juce::Result LiveSet::create(const juce::String& name) {
  const auto title = name.trim();
  if (title.isEmpty() || title.length() > kMaxName)
    return juce::Result::fail("Use a name between 1 and 64 characters.");
  if (lists_.size() > kMaxSets)
    return juce::Result::fail("Delete a setlist before adding another.");
  for (const auto& list : lists_)
    if (list.name.equalsIgnoreCase(title)) return juce::Result::fail("Choose a different name.");
  selected_ = static_cast<int>(lists_.size());
  lists_.push_back({title, {}});
  save();
  return juce::Result::ok();
}

void LiveSet::erase() {
  if (!selected_) return;
  lists_.erase(lists_.begin() + selected_);
  selected_ = 0;
  save();
}

bool LiveSet::append(const juce::String& id) {
  if (!selected_ || size() >= kMaxSlots) return false;
  for (const auto& p : lists_.front().slots)
    if (p.id == id) {
      lists_[selected_].slots.push_back(p);
      save();
      return true;
    }
  return false;
}

void LiveSet::remove(int index) {
  if (!selected_ || !juce::isPositiveAndBelow(index, size())) return;
  auto& entries = lists_[selected_].slots;
  entries.erase(entries.begin() + index);
  save();
}

void LiveSet::move(int index, int delta) {
  if (!selected_ || !juce::isPositiveAndBelow(index, size()) ||
      !juce::isPositiveAndBelow(index + delta, size())) return;
  auto& entries = lists_[selected_].slots;
  std::swap(entries[index], entries[index + delta]);
  save();
}

void LiveSet::reset() {
  errors_.assign(slots().size(), {});
  checked_ = 0;
  activeId_ = activeId(chain_);
  current_ = -1;
  for (int i = 0; i < size(); ++i)
    if (slots()[i].id == activeId_) {
      current_ = i;
      break;
    }
  cueNext();
}

void LiveSet::chainChanged(const ChainState&) {
  // Host programs and project restores can arrive while a cue is loading.
  if (activeId(chain_) != activeId_) reset();
}

int LiveSet::failed() const {
  return static_cast<int>(std::count_if(errors_.begin(), errors_.end(), [](const auto& e) { return e.isNotEmpty(); }));
}

void LiveSet::notify() {
  if (changed) changed();
}

void LiveSet::checkAll() {
  if (!size()) return;
  errors_.assign(slots().size(), {});
  checked_ = 0;
  checking_ = true;
  prepare(0, false);
}

void LiveSet::cancelCheck() {
  if (checking_) cueNext();
}

void LiveSet::cueNext() {
  checking_ = missed_ = false;
  if (size() > 0) {
    prepare((current_ + 1) % size(), false);
  } else {
    cue_ = -1;
    ready_ = switching_ = false;
    backend_.prepareLivePreset({}, {});
    notify();
  }
}

void LiveSet::prepare(int index, bool playOnReady) {
  cue_ = index;
  ready_ = missed_ = false;
  switching_ = playOnReady;
  // A background reload after a check cannot vouch for a failed entry.
  if (playOnReady) errors_[index].clear();
  backend_.prepareLivePreset(slots()[index].id, [this, index](juce::Result result) {
    errors_[index] = result.getErrorMessage();
    ready_ = result.wasOk();
    if (checking_) {
      if (++checked_ < size()) prepare(checked_, false);
      else cueNext();
    } else if (ready_ && switching_) {
      commit();
    } else {
      missed_ = switching_;
      switching_ = false;
      notify();
    }
  });
  notify();
}

void LiveSet::step(int delta) {
  if (!size() || !delta) return;
  // Keep the performer's place even if a file is missing. The first
  // stomp tries that entry, the next moves past it without editing a list.
  const int from = switching_ || missed_ ? cue_ : current_ < 0 && delta < 0 ? 0 : current_;
  play(juce::negativeAwareModulo(from + delta % size(), size()));
}

void LiveSet::play(int index) {
  if (!juce::isPositiveAndBelow(index, size())) return;
  if (checking_ || index != cue_ || error(index).isNotEmpty()) {
    checking_ = false;
    prepare(index, true);
  } else if (ready_) {
    commit();
  } else {
    switching_ = true;
    notify();
  }
}

void LiveSet::commit() {
  switching_ = ready_ = false;
  const auto id = slots()[cue_].id;
  if (!backend_.playLivePreset(id)) {
    // A program change can invalidate our staged engines while leaving
    // the same preset id selected. Honour this press at the original slot.
    prepare(cue_, true);
    return;
  }
  current_ = cue_;
  activeId_ = id;
  chain_.refresh();
  cueNext();
}

}  // namespace t3k::ui
