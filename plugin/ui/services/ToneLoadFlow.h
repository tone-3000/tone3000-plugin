// The "get a tone into the chain" flow (port of useToneLoadFlow.ts): the
// add (+) and swap entry points that open the tone browser, and the landing
// that routes a resolved tone into the remembered slot or block. The web
// parked the pending targets in sessionStorage to survive the OAuth
// redirect; this process does not reload across it, so they are fields here.
//
// While the browser is open a tone can be auditioned at the same target
// (ToneAudition): heard in the chain, then kept by picking it, or dropped
// by stopping it, picking another, or leaving the browser.
//
// The flow also decides where the browser opens. An add opens it where it
// was left. A swap opens it on the search the block's tone was picked from
// (BrowserState's origins, recorded when a pick lands); a block with no
// such record (from a preset, an earlier session) opens it on its gear type
// with every other filter clear, and a block whose gear the filter row does
// not offer (a local file) opens it where it was left.
#pragma once

#include <functional>
#include <string>

#include "BrowserState.h"
#include "ChainStore.h"
#include "ConnectionGate.h"
#include "ToneAudition.h"
#include "ToneSession.h"

namespace t3k::ui {

class ToneLoadFlow {
public:
  ToneLoadFlow(ChainStore& chain, ConnectionGate& connection, ToneSession& session, ToneAudition& audition,
               BrowserState& browser);
  ~ToneLoadFlow();

  // Open (true) or close (false) the in-plugin tone browser.
  std::function<void(bool show)> onShowBrowser;
  // A picked plug-in landed: open its card, where its editor shows.
  std::function<void(const std::string& blockId)> onPluginAdded;

  // The gallery's + / swap and the detail card's ⇄: `targetId` is an insert
  // slot (add there) or a tone block (replace it). An insert with local
  // plug-ins available can open offline. Swaps still need the catalog.
  void select(ChainSide side, const std::string& targetId, bool offerPlugins = false);
  bool hasInsertTarget() const { return !pendingInsertId_.empty(); }
  // A local effect lands directly in the slot. Success closes the browser.
  std::string pickPlugin(const juce::File&, juce::String& error);
  // Abandon the pending target (browser closed without picking, logout,
  // preset load), and with it whatever was auditioning there.
  void clearPendingTargets();

  // A card's play button: hear `tone` at the pending target, or stop it if
  // it is the one auditioning.
  void toggleAudition(const Tone& tone);
  // A card was picked: when its tone is the one auditioning it lands as it
  // plays (true, and the browser closes). Otherwise the caller resolves the
  // pick through the session as usual.
  bool pickAuditioned(const Tone& tone);

private:
  void addModel(ChainSide side, const std::string& insertBlockId, bool offerPlugins);
  void swapBlock(const std::string& blockId);
  // A resolved tone landed (a browser pick).
  void toneSelected(const Tone& tone);

  ChainStore& chain_;
  ConnectionGate& connection_;
  ToneSession& session_;
  ToneAudition& audition_;
  BrowserState& browser_;
  std::string pendingSwapId_;
  std::string pendingInsertId_;
  JUCE_DECLARE_WEAK_REFERENCEABLE(ToneLoadFlow)
};

}  // namespace t3k::ui
