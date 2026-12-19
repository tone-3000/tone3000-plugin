#pragma once

#include "core/AsyncScope.h"
#include "core/EqMatch.h"
#include "services/Services.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/Knob.h"
#include "widgets/PillButton.h"
#include "widgets/SegmentedText.h"
#include "widgets/form/FormControls.h"

namespace t3k::ui {

class EqMatchView : public juce::Component,
                    public juce::FileDragAndDropTarget,
                    private juce::ComponentListener,
                    private UiClock::Listener {
public:
  EqMatchView(Services&, std::string blockId);
  ~EqMatchView() override;
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::groupHandler(*this); }
  std::function<void(bool applied)> onClose;
  void paint(juce::Graphics&) override;
  void resized() override;
  bool isInterestedInFileDrag(const juce::StringArray& files) override;
  void filesDropped(const juce::StringArray& files, int, int) override;

private:
  void parentHierarchyChanged() override;
  void visibilityChanged() override;
  void componentVisibilityChanged(juce::Component&) override;
  void componentChildrenChanged(juce::Component&) override;
  void stopWatching();
  void cancelHidden();
  void browse();
  void load(const juce::URL& file);
  void listen();
  void tick() override;
  void updatePreview();
  void discard();
  void close(bool apply);
  void status(juce::String text);
  void drawGraph(juce::Graphics& g);

  Services& services_;
  std::string blockId_;
  std::vector<juce::Component::SafePointer<juce::Component>> ancestors_;
  std::unique_ptr<juce::FileChooser> chooser_;
  juce::ThreadPool worker_{1};
  AsyncScope scope_;
  EqMatchCapture::Ptr take_;
  std::vector<EqBand> bands_;
  std::optional<match::Spectrum> reference_, source_;
  std::vector<double> curve_;
  match::Options options_;
  juce::String name_, status_;
  double started_ = 0;
  bool loading_ = false, analysing_ = false, matched_ = false;

  PillButton load_{"Load reference", PillButton::Style::outline};
  PillButton listen_{"Listen", PillButton::Style::outline};
  Knob amount_;
  SegmentedText compare_, smoothing_, limit_;
  PillToggle protect_;
  PillButton cancel_{"Cancel", PillButton::Style::outline};
  PillButton apply_{"Apply EQ", PillButton::Style::filled};
};

}  // namespace t3k::ui
