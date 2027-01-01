// The editor owns one setlist cursor and one prepared rig while Live is
// open. A slot identifies an occurrence, not a program number: the same
// preset can appear several times without reordering a host's programs.
#pragma once

#include "ChainStore.h"
#include "PresetStore.h"
#include "UiPrefs.h"

namespace t3k::ui {

class LiveSet : private ChainStore::Listener {
public:
  struct List {
    juce::String name;
    std::vector<ActivePreset> slots;
    bool programByPosition = false;
    std::vector<int> times;  // named lists only, one time per occurrence
  };

  LiveSet(Backend&, ChainStore&, PresetStore&, UiPrefs&);
  ~LiveSet() override;

  const auto& lists() const { return lists_; }
  int selected() const { return selected_; }
  unsigned reloadCount() const { return reloadCount_; }
  const auto& slots() const { return lists_[selected_].slots; }
  int size() const { return static_cast<int>(slots().size()); }
  int current() const { return current_; }
  int cue() const { return cue_; }
  bool ready() const { return ready_; }
  bool checking() const { return checking_; }
  bool switching() const { return switching_; }
  bool missed() const { return missed_; }
  const juce::String& error(int index) const { return errors_[index]; }
  int failed() const;
  int checked() const { return checked_; }

  void select(int list);
  juce::Result setProgramByPosition(bool);
  juce::Result create(const juce::String& name);
  juce::Result erase();
  juce::Result append(const juce::String& presetId);
  juce::Result remove(int index);
  juce::Result move(int index, int delta);
  const auto& times() const { return lists_[selected_].times; }
  bool hasTimes() const;
  juce::Result setTime(int slot, int ms);
  bool armed() const { return armed_; }
  void setArmed(bool);
  void followClock();
  void checkAll();
  void cancelCheck();
  void play(int index);
  void step(int delta);

  std::function<void()> changed;

private:
  void chainChanged(const ChainState&) override;
  void load();
  juce::Result save(int occurrence = -1);
  void reset(int occurrence = -1);
  void disarm();
  void cueNext();
  void prepare(int index, bool playOnReady);
  void commit(juce::Range<int> cueWindow = {});
  void notify();

  Backend& backend_;
  ChainStore& chain_;
  UiPrefs& prefs_;
  std::vector<List> lists_{{"All presets", {}, false, {}}};
  std::vector<juce::String> errors_;
  juce::String activeId_, snapshot_;
  bool armed_ = false;
  bool writable_ = false;
  unsigned reloadCount_ = 0;
  int selected_ = 0, current_ = -1, cue_ = -1, checked_ = 0;
  bool ready_ = false, switching_ = false, checking_ = false, missed_ = false;
};

}  // namespace t3k::ui
