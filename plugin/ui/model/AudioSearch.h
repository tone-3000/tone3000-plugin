// A search by audio in the tone browser: the tones that sound most like a
// recording, nearest first, in TONE3000's Tone2Vec embedding space (NAM A2
// captures only). It stands where the text search does: the browser shows
// one or the other.
//
// The recording is embedded once (POST /embeddings) and the vector kept, so
// a filter change only asks POST /models/similar again. That endpoint
// narrows by gear, tags, makes, creators and verified creators, so those are
// the filters a search by audio keeps; the sort, the format, calibration and
// the profile lists have no part in it and leave the filter row.
// Cabinets and spaces are not offered as gear: the search is over captures,
// not impulse responses. Starting a search starts clean, with every filter
// dropped. Results are one screen: there is no second page.
#pragma once

#include <juce_core/juce_core.h>

#include "ToneQuery.h"

namespace t3k::ui {

struct AudioSearch {
  // One screen of cards (the endpoint's limit is 25).
  static constexpr int kResults = 24;
  // The lowest trending score a result can have: keeps out tones nobody has
  // used (test uploads, duplicates, abandoned captures).
  static constexpr int kMinTrendingScore = 1;

  // The picked file's name, for the search bar's chip.
  juce::String clipName;
  // The recording's vector, as POST /embeddings returned it.
  juce::var embedding;
  // The last results request failed: the chip says so and offers a retry.
  bool failed = false;

  // Whether a gear chip stays on the row during a search by audio.
  static bool offersGear(const juce::String& gear) { return gear != "cab" && gear != "space"; }
  // The body of POST /models/similar for the vector under the query's gear,
  // tags, makes, creators and verified filter.
  static juce::String requestBody(const juce::var& embedding, const ToneQuery& query);
};

}  // namespace t3k::ui
