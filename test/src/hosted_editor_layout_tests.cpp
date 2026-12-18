#include "HostedEditorLayout.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

namespace {

juce::Rectangle<int> box(const juce::RectangleList<int>& area) { return area.getBounds(); }

// A window-sized root with the docked editor's clip in a scrolling column,
// and an overlay layer above it that only covers through its children.
struct Tree {
  juce::Component root, column, card, clip, header, overlay, toast;
  Tree() {
    root.setBounds(0, 0, 1000, 600);
    root.setVisible(true);
    root.addAndMakeVisible(header);
    header.setBounds(0, 0, 1000, 100);
    root.addAndMakeVisible(column);
    column.setBounds(0, 100, 1000, 400);
    column.addAndMakeVisible(card);
    card.setBounds(100, 0, 800, 500);  // taller than the column: scrolled content
    card.addAndMakeVisible(clip);
    clip.setBounds(100, 50, 500, 400);
    root.addAndMakeVisible(overlay);
    overlay.setBounds(root.getLocalBounds());
    overlay.setInterceptsMouseClicks(false, true);
    overlay.addChildComponent(toast);
    toast.setInterceptsMouseClicks(false, false);  // as in ToastView
    toast.setBounds(150, 450, 200, 50);
  }
};

TEST(HostedEditorLayoutTest, ClipsToAncestorsAndCutsAroundLaterCovers) {
  Tree t;
  // The column ends at y 500: the clip's bottom 50 px are scrolled away.
  EXPECT_EQ(box(HostedEditorLayout::visibleArea(t.clip)), juce::Rectangle<int>(0, 0, 500, 350));
  // A transparent overlay layer covers nothing by itself.
  EXPECT_TRUE(HostedEditorLayout::visibleArea(t.clip).containsRectangle({0, 0, 500, 350}));

  // A visible toast cuts its own rectangle out of the editor.
  t.toast.setVisible(true);
  const auto cut = HostedEditorLayout::visibleArea(t.clip);
  EXPECT_FALSE(cut.intersectsRectangle({0, 300, 150, 50}));
  EXPECT_TRUE(cut.containsRectangle({0, 0, 500, 300}));
  EXPECT_TRUE(cut.containsRectangle({150, 300, 350, 50}));

  // A full-window takeover above the column hides all of it.
  juce::Component settings;
  t.root.addAndMakeVisible(settings);
  settings.setBounds(t.root.getLocalBounds());
  EXPECT_TRUE(HostedEditorLayout::visibleArea(t.clip).isEmpty());
  settings.setVisible(false);
  EXPECT_FALSE(HostedEditorLayout::visibleArea(t.clip).isEmpty());

  // Earlier siblings (the header) never cover; a hidden ancestor hides all.
  t.toast.setVisible(false);
  t.column.setBounds(0, 0, 1000, 600);
  EXPECT_EQ(box(HostedEditorLayout::visibleArea(t.clip)), juce::Rectangle<int>(0, 0, 500, 400));
  t.card.setVisible(false);
  EXPECT_TRUE(HostedEditorLayout::visibleArea(t.clip).isEmpty());
}

TEST(HostedEditorLayoutTest, ScrollingTheColumnMovesTheVisiblePart) {
  Tree t;
  t.card.setTopLeftPosition(100, -100);  // scrolled down by 100 px
  // The clip now starts at column y -50: its top 50 px are above the column.
  EXPECT_EQ(box(HostedEditorLayout::visibleArea(t.clip)), juce::Rectangle<int>(0, 50, 500, 350));
}

TEST(HostedEditorLayoutTest, FitsTheZoomShrinksToTheRoomAndStopsAtTheFloor) {
  using HostedEditorLayout::fitScale;
  using HostedEditorLayout::kMinFit;
  // Small editors follow the UI zoom.
  EXPECT_FLOAT_EQ(fitScale({400, 300}, {586, 560}, 1.0f), 1.0f);
  EXPECT_FLOAT_EQ(fitScale({400, 300}, {586 * 1.5f, 560 * 1.5f}, 1.5f), 1.5f);
  // A wide editor shrinks to the column width.
  EXPECT_NEAR(fitScale({800, 500}, {586, 560}, 1.0f), 586.0f / 800.0f, 1e-6f);
  // A tall one shrinks to the height limit.
  EXPECT_NEAR(fitScale({500, 800}, {586, 560}, 1.0f), 0.7f, 1e-6f);
  // The usual card fits a bass amp editor without hiding its lowest row.
  const float bass = fitScale({1032, 690}, {586, 243}, 1.0f);
  EXPECT_NEAR(bass, 243.0f / 690, 1e-6f);
  EXPECT_LE(std::ceil(bass * 1032), 586);
  // Past the floor it keeps a legible size and scrolls.
  EXPECT_FLOAT_EQ(fitScale({2000, 500}, {586, 560}, 1.0f), kMinFit);
  EXPECT_FLOAT_EQ(fitScale({2000, 500}, {586 * 2.0f, 560 * 2.0f}, 2.0f), 2.0f * kMinFit);
  // Before an editor has a size, or with no zoom, nothing changes.
  EXPECT_FLOAT_EQ(fitScale({0, 0}, {586, 560}, 1.25f), 1.25f);
  EXPECT_FLOAT_EQ(fitScale({400, 300}, {586, 560}, 0.0f), 1.0f);
}

TEST(HostedEditorLayoutTest, NonHostingProcessorsOfferNoEditor) {
  ChainTestProcessor proc;
  EXPECT_FALSE(proc.supportsHostedPlugins());
  EXPECT_EQ(proc.hostedPlugin("missing"), nullptr);
  proc.serviceHostedPluginsSoon();  // a no-op where effects are not hosted
}

TEST(HostedEditorLayoutTest, AnOfflineSlotHasNoEditorAnywhere) {
  juce::ValueTree stored("ChainBlock");
  stored.setProperty("pluginKey", "deaf-123456", nullptr);
  const auto slot = HostedPlugin::read(stored);
  juce::Component host;
  EXPECT_EQ(slot->dockEditor(host), nullptr);
  EXPECT_EQ(host.getNumChildComponents(), 0);
  EXPECT_FALSE(slot->editorInWindow());
  EXPECT_FALSE(slot->showEditor());
  slot->undockEditor(host);
  slot->closeEditor();
}

}  // namespace
