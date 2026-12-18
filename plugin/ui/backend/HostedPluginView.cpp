#include "HostedPluginView.h"

#include "HostedEditorLayout.h"
#include "Processor.h"

#if JUCE_PLUGINHOST_VST3 && JUCE_WINDOWS
#include <juce_gui_extra/juce_gui_extra.h>
#include <windows.h>

#include <cmath>
#include <utility>
#endif

namespace t3k::ui {

#if JUCE_PLUGINHOST_VST3 && JUCE_WINDOWS
namespace {

constexpr int kTickMs = 33;      // follows overlays, the window and the zoom
constexpr int kBar = 8;          // scrollbar thickness, design px
constexpr int kMaxHeight = 560;  // the tallest a card grows for an editor, design px

// A native child window around the vendor editor. Windows clips a child
// window only to its parent window, never to components, so the editor
// lives in this window and its region is cut to what the user can see.
class Clip final : public juce::HWNDComponent {
public:
  Clip() {
    content.addToDesktop(0);
    if (auto* peer = content.getPeer()) setHWND(peer->getNativeHandle());
  }

  ~Clip() override { setHWND(nullptr); }

  // Reparented under the app window. Showing the content any earlier would
  // flash it as a top-level window.
  bool attached() const {
    auto* hwnd = static_cast<HWND>(getHWND());
    return hwnd != nullptr && (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CHILD) != 0;
  }

  void setVisibleArea(const juce::RectangleList<int>& area) {
    auto* hwnd = static_cast<HWND>(getHWND());
    auto* peer = getPeer();
    if (hwnd == nullptr || peer == nullptr || getWidth() <= 0 || getHeight() <= 0) return;
    // The same physical box HWNDComponent gives the window.
    const auto box = peer->getAreaCoveredBy(*this).toFloat() * static_cast<float>(peer->getPlatformScaleFactor());
    // A transform on NativeEditor can change the physical rectangle with
    // no logical resize notification on the card.
    if (box != previousBox_) {
      previousBox_ = box;
      updateHWNDBounds();
    }
    const auto scale = juce::AffineTransform::scale(box.getWidth() / static_cast<float>(getWidth()),
                                                    box.getHeight() / static_cast<float>(getHeight()));
    juce::Array<juce::Rectangle<int>> rects;
    for (const auto& r : area) rects.add(r.toFloat().transformedBy(scale).getSmallestIntegerContainer());
    if (rects == applied_) return;
    applied_ = rects;
    auto region = CreateRectRgn(0, 0, 0, 0);
    for (const auto& r : rects) {
      auto part = CreateRectRgn(r.getX(), r.getY(), r.getRight(), r.getBottom());
      CombineRgn(region, region, part, RGN_OR);
      DeleteObject(part);
    }
    // The system owns the region once it is set.
    if (SetWindowRgn(hwnd, region, TRUE) == 0) DeleteObject(region);
  }

  struct Content final : juce::Component {
    Content() { setOpaque(true); }
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }
  } content;

private:
  juce::Rectangle<float> previousBox_;
  juce::Array<juce::Rectangle<int>> applied_{juce::Rectangle<int>(-1, -1, 0, 0)};
};

class HostedPluginView final : public PluginView,
                               private juce::Timer,
                               private juce::AsyncUpdater,
                               private juce::ComponentListener,
                               private juce::ScrollBar::Listener {
public:
  HostedPluginView(TONE3000Processor& processor, std::string blockId)
      : processor_(processor), id_(std::move(blockId)) {
    addAndMakeVisible(*clip_);
    for (auto* bar : {&hbar_, &vbar_}) {
      bar->addListener(this);
      addChildComponent(*bar);
    }
    place_ = resolve(processor_.hostedPlugin(id_));
    startTimer(kTickMs);
  }

  ~HostedPluginView() override {
    // Closing a vendor editor may dispatch pending messages. The card
    // that owns this view is already being destroyed.
    onChanged = nullptr;
    stopTimer();
    cancelPendingUpdate();
    undock();
  }

  Place place() const override { return place_; }

  void popOut() override {
    const juce::Component::SafePointer<juce::Component> self(this);
    undock();
    // Vendor code can pump messages and close the card underneath us.
    if (self == nullptr) return;
    processor_.showHostedEditor(id_);
    if (self != nullptr) refresh();
  }

  void bringBack() override {
    const juce::Component::SafePointer<juce::Component> self(this);
    if (const auto plugin = processor_.hostedPlugin(id_)) plugin->closeEditor();
    if (self != nullptr) refresh();
  }

  int heightFor(int width) override {
    const auto* editor = editor_.getComponent();
    if (editor == nullptr || zoom_ <= 0.0f) return 0;
    const auto w = static_cast<float>(editor->getWidth()) / zoom_;
    auto h = static_cast<float>(editor->getHeight()) / zoom_;
    if (w > static_cast<float>(width) + 0.5f) h += kBar;
    return juce::jlimit(0, kMaxHeight, static_cast<int>(std::ceil(h)));
  }

  // Vendor scaling waits for the next tick, outside the card's layout.
  void resized() override {
    if (getWidth() != std::exchange(lastWidth_, getWidth())) refit_ = true;
    layoutEditor();
  }

private:
  // Moves the clip region with the scrolling column at once, not a tick later.
  struct Watcher final : juce::ComponentMovementWatcher {
    explicit Watcher(HostedPluginView& v) : ComponentMovementWatcher(v.clip_.get()), view(v) {}
    void componentMovedOrResized(bool, bool) override { view.updateClip(); }
    void componentPeerChanged() override {}
    void componentVisibilityChanged() override { view.updateClip(); }
    using ComponentMovementWatcher::componentMovedOrResized;
    using ComponentMovementWatcher::componentVisibilityChanged;
    HostedPluginView& view;
  };

  static Place resolve(const HostedPlugin::Ptr& plugin) {
    if (plugin == nullptr) return Place::none;
    return plugin->editorInWindow() ? Place::window : Place::inside;
  }

  void timerCallback() override { refresh(); }
  void handleAsyncUpdate() override {
    if (onChanged) onChanged();
  }

  // Vendor code can pump messages and delete this view, so the guard is
  // reset by hand, only while the view still exists.
  void refresh() {
    if (refreshing_) return;
    refreshing_ = true;
    const juce::Component::SafePointer<juce::Component> self(this);
    update();
    if (self != nullptr) refreshing_ = false;
  }

  void update() {
    const juce::Component::SafePointer<juce::Component> self(this);
    {
      auto plugin = processor_.hostedPlugin(id_);
      const auto place = resolve(plugin);
      // A reconnect or undo can attach another instance to the block, and
      // opening the window deletes the docked editor.
      if (editor_ == nullptr || place != Place::inside || dockedPlugin_.lock() != plugin) {
        undock();
        if (self == nullptr) return;
      }
      if (place == Place::inside && editor_ == nullptr && isShowing() && clip_->attached()) {
        dock(plugin);
        if (self == nullptr) return;
      }
      if (place != place_) {
        place_ = place;
        triggerAsyncUpdate();
      }
    }  // never hold the effect between ticks
    const auto zoom = juce::Component::getApproximateScaleFactorForComponent(this);
    const bool zoomed = std::abs(zoom - zoom_) > 0.001f;
    if (std::exchange(refit_, false) || zoomed) {
      zoom_ = zoom;
      fit();
      if (self == nullptr) return;
      layoutEditor();
      if (zoomed) triggerAsyncUpdate();  // the editor's height in design px changed
    }
    updateClip();
  }

  void dock(const HostedPlugin::Ptr& plugin) {
    const juce::Component::SafePointer<juce::Component> self(this);
    const auto host = clip_;
    host->content.setVisible(true);
    if (!self) return;
    auto* editor = plugin->dockEditor(host->content);
    if (self == nullptr) {
      plugin->undockEditor(host->content);
      return;
    }
    if (editor == nullptr) return;
    editor_ = editor;
    dockedPlugin_ = plugin;
    editor->addComponentListener(this);
    natural_ = {static_cast<float>(editor->getWidth()), static_cast<float>(editor->getHeight())};
    applied_ = 1.0f;
    // The generic editor scales by transform, which the layout does not measure.
    scales_ = dynamic_cast<juce::GenericAudioProcessorEditor*>(editor) == nullptr;
    zoom_ = juce::Component::getApproximateScaleFactorForComponent(this);
    fit();
    if (self == nullptr) return;
    layoutEditor();
    triggerAsyncUpdate();
    processor_.serviceHostedPluginsSoon();
  }

  void undock() {
    const bool had = editor_ != nullptr;
    if (auto* editor = editor_.getComponent()) editor->removeComponentListener(this);
    editor_ = nullptr;
    const auto plugin = dockedPlugin_.lock();
    dockedPlugin_.reset();
    if (had) {
      hbar_.setVisible(false);
      vbar_.setVisible(false);
      if (onChanged) triggerAsyncUpdate();
    }
    if (plugin) {
      const auto host = clip_;
      const juce::Component::SafePointer<juce::Component> self(this);
      plugin->undockEditor(host->content);
      if (self != nullptr) processor_.serviceHostedPluginsSoon();
    }
  }

  // Ask a scale-aware editor for the UI zoom, shrunk to fit the card.
  void fit() {
    auto* editor = editor_.getComponent();
    if (editor == nullptr || !scales_ || zoom_ <= 0.0f || getWidth() <= 0) return;
    const juce::Point<float> room(static_cast<float>(getWidth()) * zoom_, static_cast<float>(kMaxHeight) * zoom_);
    // Use the original dimensions. A vendor may resize asynchronously or
    // round requests to the nearest supported zoom. Height changes alone
    // must not feed back into a new scale request.
    const auto scale = HostedEditorLayout::fitScale(natural_, room, zoom_);
    if (std::abs(scale - applied_) < 0.005f) return;
    const auto plugin = dockedPlugin_.lock();
    if (!plugin) return;
    const auto host = clip_;
    const juce::Component::SafePointer<juce::Component> self(this);
    const bool sent = plugin->setDockScale(host->content, scale);
    if (self == nullptr) return;
    if (sent)
      applied_ = scale;
    else
      refit_ = true;  // A nested vendor callback can temporarily own the editor.
  }

  // The editor sits in desktop units inside the clip: centred when it fits,
  // scrolled by the bars when it does not.
  void layoutEditor() {
    auto area = getLocalBounds();
    auto* editor = editor_.getComponent();
    if (editor == nullptr || zoom_ <= 0.0f) {
      hbar_.setVisible(false);
      vbar_.setVisible(false);
      clip_->setBounds(area);
      updateClip();
      return;
    }
    const auto w = static_cast<float>(editor->getWidth()) / zoom_;
    const auto h = static_cast<float>(editor->getHeight()) / zoom_;
    bool wide = w > static_cast<float>(area.getWidth()) + 0.5f;
    const bool tall = h > static_cast<float>(area.getHeight() - (wide ? kBar : 0)) + 0.5f;
    wide = wide || (tall && w > static_cast<float>(area.getWidth() - kBar) + 0.5f);
    if (tall) vbar_.setBounds(area.removeFromRight(kBar));
    if (wide) hbar_.setBounds(area.removeFromBottom(kBar));
    vbar_.setVisible(tall);
    hbar_.setVisible(wide);
    clip_->setBounds(area);

    const double viewW = area.getWidth() * zoom_, viewH = area.getHeight() * zoom_;
    hbar_.setRangeLimits(0.0, editor->getWidth(), juce::dontSendNotification);
    hbar_.setCurrentRange(hbar_.getCurrentRangeStart(), viewW, juce::dontSendNotification);
    vbar_.setRangeLimits(0.0, editor->getHeight(), juce::dontSendNotification);
    vbar_.setCurrentRange(vbar_.getCurrentRangeStart(), viewH, juce::dontSendNotification);
    for (auto* bar : {&hbar_, &vbar_}) bar->setSingleStepSize(24.0 * zoom_);
    const int x = wide ? -juce::roundToInt(hbar_.getCurrentRangeStart())
                       : juce::roundToInt((viewW - editor->getWidth()) / 2.0);
    const int y = tall ? -juce::roundToInt(vbar_.getCurrentRangeStart()) : 0;
    editor->setTopLeftPosition(x, y);
    updateClip();
  }

  void updateClip() {
    if (clip_->isShowing()) clip_->setVisibleArea(HostedEditorLayout::visibleArea(*clip_));
  }

  void componentMovedOrResized(juce::Component&, bool, bool wasResized) override {
    if (!wasResized) return;
    layoutEditor();
    triggerAsyncUpdate();
  }
  void componentBeingDeleted(juce::Component&) override { triggerAsyncUpdate(); }
  void scrollBarMoved(juce::ScrollBar*, double) override { layoutEditor(); }

  TONE3000Processor& processor_;
  const std::string id_;
  // Keep the native parent alive if the view is dismissed inside a vendor callback.
  std::shared_ptr<Clip> clip_ = std::make_shared<Clip>();
  Watcher watcher_{*this};
  juce::ScrollBar hbar_{false}, vbar_{true};
  juce::Component::SafePointer<juce::AudioProcessorEditor> editor_;
  std::weak_ptr<HostedPlugin> dockedPlugin_;
  Place place_ = Place::none;
  juce::Point<float> natural_;
  int lastWidth_ = -1;
  float zoom_ = 0.0f, applied_ = 1.0f;
  bool scales_ = true, refreshing_ = false, refit_ = false;
};

}  // namespace
#endif

std::unique_ptr<PluginView> makeHostedPluginView(TONE3000Processor& processor, const std::string& blockId) {
#if JUCE_PLUGINHOST_VST3 && JUCE_WINDOWS
  return std::make_unique<HostedPluginView>(processor, blockId);
#else
  juce::ignoreUnused(processor, blockId);
  return nullptr;
#endif
}

}  // namespace t3k::ui
