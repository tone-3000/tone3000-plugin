// The TONE3000 identity of local files. Native stamps each local model with
// the hash of what it plays (ContentHash.h); signed in, that hash finds the
// catalog tone the file is a copy of, and the block is shown as that tone:
// its artwork, title, gear, creator, counts and page, over the files the
// user loaded.
//
// The identity is derived, never stored: the block, its audio and its
// native state stay exactly what the file made them, and a preset or project
// opened anywhere finds the same tone again from the same content. Each
// block is asked about for the file it is playing. A tone that is found
// brings its whole pack with it: its model list carries every model's
// hash, so the other files of the same tone are known without asking, and
// moving between them changes nothing on screen. A file from elsewhere is
// asked about on its own, and is shown as its own tone or as the plain
// file it is. Answers are kept for the editor's lifetime and dropped at
// sign-out: a match can be one of the account's private tones.
#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <optional>
#include <set>

#include "ChainStore.h"
#include "ToneSession.h"
#include "core/AsyncScope.h"
#include "model/ChainState.h"
#include "model/Tone.h"

namespace t3k::ui {

class ToneIdentity : private ChainStore::Listener, private ToneSession::Listener {
public:
  struct Listener {
    virtual ~Listener() = default;
    // A file's tone was found, or every identity was dropped (sign-out):
    // what shown() answers may have changed.
    virtual void toneIdentityChanged() = 0;
  };

  // A failed lookup (offline, API down) is asked again once this old, the
  // next time the chain or the session changes.
  static constexpr int kRetryMs = 30'000;

  ToneIdentity(ChainStore& chain, ToneSession& session);
  ~ToneIdentity() override;

  void addListener(Listener* l) { listeners_.add(l); }
  void removeListener(Listener* l) { listeners_.remove(l); }

  // The catalog tone the block's playing file is a copy of; null for a
  // catalog block, and while a local file's tone is unknown or there is none.
  const Tone* find(const ChainItem& block) const;
  // The block as it is shown: a matched local block wears its catalog tone
  // (and keeps `local` and its own model list); any other block is itself.
  ChainItem shown(const ChainItem& block) const;

  // A fresher copy of a tone (the detail card's fetch, a favorite toggle):
  // the files matched to it are shown with it from here on.
  void refresh(const Tone& tone);

  // Clock, replaceable by tests.
  std::function<juce::int64()> now = [] { return juce::Time::currentTimeMillis(); };

private:
  struct Answer {
    enum class State { asking, known, failed };
    State state = State::asking;
    std::optional<Tone> tone;   // known: the match, if any
    juce::int64 failedAtMs = 0;  // failed
  };

  void chainChanged(const ChainState& state) override;
  void sessionChanged() override;
  // Ask about every playing local file that has no answer yet.
  void resolve();
  void ask(const juce::String& contentHash);
  // The rest of a found tone's pack: its models' hashes, answered with it.
  void learnPack(const Tone& tone);
  // A block is playing one of these files: what it is shown as has changed.
  bool playing(const std::set<juce::String>& contentHashes) const;
  void announce();

  ChainStore& chain_;
  ToneSession& session_;
  std::map<juce::String, Answer> answers_;  // by content hash
  std::set<int> packs_;                     // tone ids whose model list was asked for
  AsyncScope scope_;
  juce::ListenerList<Listener> listeners_;
};

}  // namespace t3k::ui
