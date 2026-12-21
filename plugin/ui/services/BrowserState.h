// What the Select tone screen remembers between visits: the browser is
// mounted only while open, so its query, filter row and last page live
// here for the editor's lifetime instead. Plain data; ToneBrowser and
// FilterBar read and write it directly.
//
// It also remembers where each tone block's tone was picked from, so a swap
// reopens the screen there (ToneLoadFlow).
#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <optional>
#include <string>

#include "ToneSession.h"
#include "model/ToneQuery.h"

namespace t3k::ui {

// Where in the catalog the screen stands: what it asks for and which page.
struct BrowserView {
  ToneQuery query;
  int page = 1;

  bool operator==(const BrowserView& o) const { return query == o.query && page == o.page; }
  bool operator!=(const BrowserView& o) const { return !(*this == o); }
};

struct BrowserState {
  ToneQuery query;
  // The search by audio in force, if any: it stands where `query.text`
  // does, and `result` is then its one screen of nearest tones.
  std::optional<AudioSearch> audio;
  bool filtersExpanded = false;
  int page = 1;
  // The page last shown, rendered again at once on return; it only
  // refreshes on the user's next search, filter change or page turn.
  std::optional<TonePage> result;
  // Whether `result` is the signed-out preview's trending feed (one page,
  // narrowed by `query.gear` alone) rather than a page of the signed-in
  // search: a return reuses it only while the session state still matches.
  bool resultIsTrending = false;
  // Creator avatar URLs by name, from every Creators lookup so far. A
  // picked creator pins to the top of the menu whatever the search shows;
  // this keeps its avatar once the lookup no longer returns it.
  std::map<juce::String, juce::String> creatorAvatars;

  BrowserView view() const { return {query, page}; }
  // Stand the screen at `target`. The page last shown is kept only when it
  // is that view's; otherwise the next visit fetches, and a search by audio
  // (which belongs to the view it was made in) goes.
  void show(const BrowserView& target) {
    if (target == view()) return;
    query = target.query;
    page = target.page;
    result.reset();
    audio.reset();
  }

  // The view a tone block's tone was picked from, by block id. It holds for
  // as long as the block still carries that tone: an undo or a preset that
  // puts another tone there leaves the entry unused.
  struct Origin {
    int toneId = 0;
    BrowserView view;
  };
  std::map<std::string, Origin> origins;

  void rememberOrigin(const std::string& blockId, int toneId) { origins[blockId] = {toneId, view()}; }
  const BrowserView* originOf(const std::string& blockId, int toneId) const {
    const auto it = origins.find(blockId);
    return it != origins.end() && it->second.toneId == toneId ? &it->second.view : nullptr;
  }
};

}  // namespace t3k::ui
