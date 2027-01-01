#include "LiveSet.h"
#include "CueTimes.h"

#include <algorithm>
#include <limits>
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
  for (const auto& p : presets.presets()) lists_.front().slots.push_back({p.id, p.name});
  load();
  chain_.addListener(this);
  backend_.setLiveStep([this](int delta) { step(delta); });
  backend_.setLiveProgram([this](int program) {
    if (!backend_.receivesMidiPrograms() || !lists_[selected_].programByPosition) return false;
    // Never let an unused position load an unrelated library preset.
    play(program);
    return true;
  });
  reset();
}

void LiveSet::load() {
  ++reloadCount_;
  lists_.resize(1);
  selected_ = 0;
  std::map<juce::String, juce::String> names;
  for (const auto& p : lists_.front().slots) names.emplace(p.id, p.name);
  snapshot_ = prefs_.get(kSets);
  const auto data = juce::JSON::parse(snapshot_);
  const auto selected = prefs_.get(kSelected);
  // Don't replace a collection we could only read in part.
  writable_ = snapshot_.isEmpty();
  if (const auto* sets = data.getArray()) {
    writable_ = sets->size() <= kMaxSets;
    for (const auto& set : *sets) {
      if (lists_.size() > kMaxSets) break;
      const auto* slots = set["slots"].getArray();
      const auto name = set["name"].toString().trim();
      if (!slots || name.isEmpty() || name.length() > kMaxName || !set["name"].isString()) {
        writable_ = false;
        continue;
      }
      if (slots->size() > kMaxSlots) writable_ = false;
      List list{name, {}, false, {}};
      if (set.hasProperty("programByPosition")) {
        const auto mode = set["programByPosition"];
        if (mode.isBool()) list.programByPosition = static_cast<bool>(mode);
        else writable_ = false;
      }
      for (const auto& slot : *slots) {
        if (list.slots.size() >= kMaxSlots) break;
        const auto id = slot["id"].toString();
        if (id.isEmpty() || !slot["id"].isString() || !slot["name"].isString()) {
          writable_ = false;
          // Keep the program number. Only user: and factory: IDs can
          // resolve, and an empty ID would cancel the preparation.
          list.slots.push_back({"invalid:", "Invalid preset"});
          continue;
        }
        // A missing file keeps its place and its last known name.
        const auto it = names.find(id);
        list.slots.push_back({id, it == names.end() ? slot["name"].toString() : it->second});
      }
      list.times.assign(list.slots.size(), cueTimes::manual);
      if (set.hasProperty("cueTimesMs")) {
        const auto* times = set["cueTimesMs"].getArray();
        if (!times || times->size() != static_cast<int>(list.times.size())) {
          writable_ = false;
        } else {
          for (int i = 0; i < times->size(); ++i) {
            const auto& value = times->getReference(i);
            const int ms = value.isInt() ? static_cast<int>(value) : cueTimes::limit;
            if (ms < -1 || ms >= cueTimes::limit ||
                (ms >= 0 && std::find(list.times.begin(), list.times.end(), ms) != list.times.end())) {
              writable_ = false;
              list.times.assign(list.slots.size(), cueTimes::manual);
              break;
            }
            list.times[i] = ms;
          }
        }
      }
      if (name == selected) selected_ = static_cast<int>(lists_.size());
      lists_.push_back(std::move(list));
    }
  }
}

LiveSet::~LiveSet() {
  disarm();
  chain_.removeListener(this);
  backend_.setLiveStep({});
  backend_.setLiveProgram({});
  backend_.prepareLivePreset({}, {});
}

juce::Result LiveSet::save(int occurrence) {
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
    if (list.programByPosition) set->setProperty("programByPosition", true);
    if (std::any_of(list.times.begin(), list.times.end(), [](int ms) { return ms >= 0; })) {
      juce::Array<juce::var> times;
      for (int ms : list.times) times.add(ms);
      set->setProperty("cueTimesMs", times);
    }
    sets.add(juce::var(set));
  }
  const auto next = juce::JSON::toString(juce::var(sets), true);
  if (!writable_ || !prefs_.replaceIfCurrent(kSets, snapshot_, next)) {
    // Discard the attempted edit. The winning list may have different
    // positions, so no cue or offline result from the old copy is valid.
    load();
    reset();
    return juce::Result::fail(writable_ ? "Setlists changed or could not be saved. Check the list and try again."
                                       : "Cannot edit these setlists. Check the app version and local settings.");
  }
  snapshot_ = next;
  prefs_.set(kSelected, lists_[selected_].name);
  reset(occurrence);
  return juce::Result::ok();
}

void LiveSet::select(int list) {
  if (list == selected_ || list < 0 || list >= static_cast<int>(lists_.size())) return;
  selected_ = list;
  prefs_.set(kSelected, lists_[list].name);
  reset();
}

juce::Result LiveSet::setProgramByPosition(bool enabled) {
  if (!backend_.receivesMidiPrograms()) return juce::Result::fail("VST3 uses library programs. Map Next and Previous instead.");
  if (selected_ == 0 || lists_[selected_].programByPosition == enabled) return juce::Result::ok();
  lists_[selected_].programByPosition = enabled;
  return save(current_);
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
  lists_.push_back({title, {}, false, {}});
  return save();
}

juce::Result LiveSet::erase() {
  if (!selected_) return juce::Result::fail("Choose a setlist to delete.");
  lists_.erase(lists_.begin() + selected_);
  selected_ = 0;
  return save();
}

juce::Result LiveSet::append(const juce::String& id) {
  if (!selected_) return juce::Result::fail("Choose a setlist to edit.");
  if (size() >= kMaxSlots) return juce::Result::fail("This setlist is full. Create another to add more presets.");
  for (const auto& p : lists_.front().slots)
    if (p.id == id) {
      lists_[selected_].slots.push_back(p);
      lists_[selected_].times.push_back(cueTimes::manual);
      return save(current_);
    }
  return juce::Result::fail("Choose a saved preset to add.");
}

juce::Result LiveSet::remove(int index) {
  if (!selected_ || !juce::isPositiveAndBelow(index, size()))
    return juce::Result::fail("Choose a setlist position to remove.");
  auto& entries = lists_[selected_].slots;
  entries.erase(entries.begin() + index);
  auto& times = lists_[selected_].times;
  times.erase(times.begin() + index);
  return save(current_ == index ? -1 : current_ > index ? current_ - 1 : current_);
}

juce::Result LiveSet::move(int index, int delta) {
  if (!selected_ || !juce::isPositiveAndBelow(index, size()) ||
      !juce::isPositiveAndBelow(index + delta, size()))
    return juce::Result::fail("Choose a setlist position that can move.");
  auto& entries = lists_[selected_].slots;
  std::swap(entries[index], entries[index + delta]);
  auto& times = lists_[selected_].times;
  std::swap(times[index], times[index + delta]);
  return save(current_ == index ? index + delta : current_ == index + delta ? index : current_);
}

bool LiveSet::hasTimes() const {
  // A malformed list can still be played manually. Never follow a partial track.
  return writable_ && std::any_of(times().begin(), times().end(), [](int ms) { return ms >= 0; });
}

juce::Result LiveSet::setTime(int index, int ms) {
  if (!selected_ || !juce::isPositiveAndBelow(index, size()) || ms < -1 || ms >= cueTimes::limit)
    return juce::Result::fail("Choose a position and a valid time.");
  if (times()[index] == ms) return juce::Result::ok();
  if (ms >= 0 && std::find(times().begin(), times().end(), ms) != times().end())
    return juce::Result::fail("Another position already uses this time.");
  lists_[selected_].times[index] = ms;
  return save(current_);
}

void LiveSet::disarm() {
  if (!armed_) return;
  armed_ = false;
  backend_.enableLiveClock(false);
}

void LiveSet::setArmed(bool enabled) {
  if (enabled == armed_) return;
  if (!enabled) {
    disarm();
    return cueNext();
  }
  if (!hasTimes() || checking_ || switching_) return;
  armed_ = true;
  backend_.enableLiveClock(true);
  cueNext();
}

// Called only on the message thread. Preparation never commits a timed cue
// directly. A seek or stop can invalidate it while the worker is running.
void LiveSet::followClock() {
  if (!armed_) return;
  const int ms = backend_.liveClockMs();
  if (ms < 0) return;  // Preserve the staged cue across a pause or missing host block.
  const auto window = cueTimes::at(times(), ms);
  const bool due = window.due >= 0 && window.due != current_;
  const int wanted = due ? window.due : window.next;
  if (wanted != cue_) {
    if (wanted < 0) return cueNext();
    return prepare(wanted, false);
  }
  if (!due) return;
  if (error(cue_).isNotEmpty() && !ready_) {
    disarm();
    missed_ = true;
    return notify();
  }
  if (ready_) commit({times()[window.due], window.next < 0 ? std::numeric_limits<int>::max()
                                                         : times()[window.next]});
}

void LiveSet::reset(int occurrence) {
  disarm();
  errors_.assign(slots().size(), {});
  checked_ = 0;
  activeId_ = activeId(chain_);
  // Editing a running set must follow the playing occurrence, even when
  // several songs share a preset. A new list has only the preset id.
  current_ = occurrence;
  if (!juce::isPositiveAndBelow(current_, size()) || slots()[current_].id != activeId_) {
    current_ = -1;
    for (int i = 0; i < size(); ++i)
      if (slots()[i].id == activeId_) {
        current_ = i;
        break;
      }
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
  disarm();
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
  const int next = armed_ ? cueTimes::at(times(), backend_.liveClockMs()).next
                          : size() ? (current_ + 1) % size() : -1;
  if (next >= 0) {
    if (armed_ && cue_ == next && ready_) return notify();
    prepare(next, false);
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
  // A timed retry must wait for this attempt before deciding to disarm.
  if (armed_) errors_[index].clear();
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
  disarm();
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

void LiveSet::commit(juce::Range<int> cueWindow) {
  switching_ = ready_ = false;
  const auto id = slots()[cue_].id;
  if (!backend_.playLivePreset(id, cueWindow)) {
    // A program change can invalidate our staged engines while leaving
    // the same preset id selected. Honour this press at the original slot.
    prepare(cue_, !armed_);
    return;
  }
  current_ = cue_;
  activeId_ = id;
  chain_.refresh();
  cueNext();
}

}  // namespace t3k::ui
