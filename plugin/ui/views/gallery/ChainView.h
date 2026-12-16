// Chain gallery (ChainView.tsx): blocks as square image tiles in horizontal
// lanes over a ghost rail of plus circles. The lanes sit in signal order:
// the shared head (a branched rig), the chain or the two L/R chains (stereo,
// with the pan rail on the left), the shared tail (a merged rig). In stereo
// a shared lane is centred between the two chains, and the branch and merge
// points are drawn where the rails split and join. This component owns the
// drag orchestration: the lane lists are mirrored into optimistic local
// state, so cross-lane drags reflow the target lane live and drops land
// without any snap-back while the native roundtrip completes. Tap/click
// opens the detail takeover.
#pragma once

#include <array>

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "GalleryLane.h"
#include "GalleryTile.h"
#include "SplitPanel.h"
#include "StereoPanRail.h"
#include "services/ChainStore.h"
#include "services/Services.h"
#include "widgets/ContextMenu.h"
#include "widgets/DragScroller.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

class ChainView : public juce::Component, public TileDragHost, private ChainStore::Listener, private UiPrefs::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::ignoredHandler(*this); }
  // Shared 24px under the header and above the faceplate (Plugin.tsx).
  static constexpr int kPadY = 24;
  static constexpr int kPadX = 24;

  explicit ChainView(Services& services);
  ~ChainView() override;

  // Preset load / reset: back to the gallery at the left edge.
  void returnToGallery();

  // Open the detail takeover for a block.
  std::function<void(const std::string& blockId)> onOpenBlock;
  // Launch the Select flow: `insertBlockId` adds, a tone block's id swaps.
  std::function<void(ChainSide side, const std::string& targetBlockId)> onSelectTone;

  // Keyboard focus to a block's tile, or the first control if it is gone.
  void focusTile(const std::string& blockId);

  // The lane: the main screen's scroller.
  DragScroller& scroller() { return *scroller_; }

  void paint(juce::Graphics& g) override;
  void paintOverChildren(juce::Graphics& g) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress& key) override;

  // TileDragHost
  void tileDragStart(GalleryTile& tile, const juce::MouseEvent& e) override;
  void tileDragMove(const juce::MouseEvent& e) override;
  void tileDragEnd(const juce::MouseEvent& e) override;
  bool tileKey(GalleryTile& tile, const juce::KeyPress& key) override;

private:
  class Ghost;
  class Column;
  // The items of every lane, indexed by ChainSide.
  struct Lanes {
    std::array<std::vector<ChainItem>, kNumLanes> items;
    std::vector<ChainItem>& of(ChainSide side) { return items[static_cast<size_t>(side)]; }
    const std::vector<ChainItem>& of(ChainSide side) const { return items[static_cast<size_t>(side)]; }
    std::optional<ChainSide> sideOf(const std::string& id) const;
    std::string lastTone(ChainSide side) const;
    const ChainItem* find(ChainSide side, const std::string& id) const;
  };
  // A branch or merge point: the dot that removes it (GalleryLane::
  // makeJunction) and, while that routing is set, where the rails meet, in
  // column coordinates: `x`, the shared lane's edge on the middle line and
  // each chain's edge on its row.
  struct Junction {
    std::unique_ptr<juce::Component> dot;
    std::optional<int> x;
    int sharedEdge = 0, leftEdge = 0, rightEdge = 0;
  };
  // Id of the ⌥-duplicate stand-in: the inert copy of the dragged block that
  // holds its home slot while the standard drag machinery runs untouched.
  static constexpr const char* kStandInId = "__duplicate-stand-in__";

  void chainChanged(const ChainState& state) override;
  void syncFromNative();
  void applyLanes();
  void describeTiles();
  void layoutColumn();
  GalleryLane& lane(ChainSide side) { return *laneViews_[static_cast<size_t>(side)]; }
  bool live(ChainSide side) const { return services_.chain.state().live(side); }
  // The lane before / after `side` in signal order that a tile stepping off
  // its end lands in (`home`: the chain to pick where there are two).
  std::optional<ChainSide> laneBefore(ChainSide side, ChainSide home) const;
  std::optional<ChainSide> laneAfter(ChainSide side, ChainSide home) const;
  // Routing dots follow the state; none while a drag is in flight.
  void applyRouting(bool interactive);
  // The keyboard focus is on a routing dot.
  bool routingFocused() const;
  void focusRouting(const Junction& point, const std::vector<std::string>& ahead);
  void prefChanged(const juce::String& key) override;
  void updateBranchControl();
  void toggleBranchMenu();
  void openAtBranch(Popover& panel);
  void removeBranch();
  bool stereo() const { return live(ChainSide::right); }
  int tileSize() const;

  // Drag machinery (pointer and keyboard share it).
  void beginSort(GalleryTile& tile, bool pointer);
  // After a lane rebuild: hide the pointer-dragged tile's slot (the ghost
  // travels instead) or dim the keyboard-sorted tile in place.
  void markActive();
  void setDuplicateStandIn(bool on);
  void moveActiveTo(ChainSide side, int index);
  void commitSort();
  // Drop the drag state and return to native's lanes (a cancel, or the
  // tail of a commit).
  void finishSort();
  void saveScroll();

  Services& services_;
  Lanes native_, lanes_;
  bool dragging_ = false;
  std::string activeId_;
  ChainSide originSide_ = ChainSide::left;
  bool duplicating_ = false;
  bool keyboardSort_ = false;

  StereoPanRail rail_;
  std::unique_ptr<DragScroller> scroller_;
  std::unique_ptr<Column> column_;
  bool restorePending_ = true;
  std::array<std::unique_ptr<GalleryLane>, kNumLanes> laneViews_;  // by ChainSide
  Junction branchPoint_, mergePoint_;
  std::unique_ptr<BranchButton> branchButton_;
  std::unique_ptr<ContextMenu> branchMenu_;
  std::unique_ptr<SplitPanel> splitPanel_;
  std::unique_ptr<Ghost> ghost_;
  juce::Point<int> grabOffset_;
};

}  // namespace t3k::ui
