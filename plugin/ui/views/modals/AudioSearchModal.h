// The Search by Audio dialog (Select Tone mockups, "Search by Audio"): pick
// or drop a recording, watch it upload, then Search.
//
//   empty      the drop zone: "Drag and drop or click to browse"; a file
//              that cannot be used, or an upload that failed, says so under
//              it and outlines the zone in red
//   uploading  the file is converted (AudioClip) and staged with TONE3000,
//              a bar following the upload
//   ready      the clip's length and waveform, its name and size; Search is
//              live
//   searching  Search was pressed: the recording is being embedded, the
//              button reads "Searching"; a failure returns to ready with
//              "Search failed. Try again."
//
// Once the vector is in hand the dialog is done: onSearch hands the search
// to the tone browser, which shows the clip in its search box while the
// results load. A staged upload works once, so Search after a failure stages
// the clip again first.
//
// A file dropped anywhere on the dialog is taken; one dropped on the tone
// browser opens the dialog already uploading it (`initialFile`). Search by
// audio needs a session: the browser only offers it signed in.
#pragma once

#include <functional>
#include <memory>
#include <optional>

#include "core/AsyncScope.h"
#include "model/AudioSearch.h"
#include "services/AudioClip.h"
#include "services/Services.h"
#include "widgets/HitZone.h"
#include "widgets/IconButton.h"
#include "widgets/ModalLayer.h"
#include "widgets/PillButton.h"
#include "widgets/RichTextView.h"

namespace t3k::ui {

class AudioSearchModal : public ModalLayer, public juce::FileDragAndDropTarget {
public:
  static constexpr int kWidth = 420;

  AudioSearchModal(Backdrop backdrop, Services& services);
  ~AudioSearchModal() override;

  // Close, Escape.
  std::function<void()> onDismiss;
  // The recording is embedded: the browser runs the search.
  std::function<void(AudioSearch)> onSearch;

  bool isInterestedInFileDrag(const juce::StringArray&) override { return stage_ != Stage::searching; }
  void fileDragEnter(const juce::StringArray&, int, int) override { setDragOver(true); }
  void fileDragExit(const juce::StringArray&) override { setDragOver(false); }
  void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
  class Panel;
  enum class Stage { empty, uploading, ready, searching };
  enum class Problem { none, file, upload, search };

  void browse();
  // Convert and stage a picked or dropped file.
  void take(const juce::URL& file);
  void stage(std::function<void(float)> progress, std::function<void(Result<juce::String>)> done);
  void search();
  void embed();
  void setStage(Stage stage, Problem problem = Problem::none);
  void setDragOver(bool over);
  void refresh();

  Services& services_;
  AudioClipLoader loader_;
  AsyncScope scope_;  // the file in hand: a newer one orphans the old one's replies
  std::unique_ptr<juce::FileChooser> chooser_;

  Stage stage_ = Stage::empty;
  Problem problem_ = Problem::none;
  bool dragOver_ = false;
  juce::String pendingName_;  // while uploading
  float progress_ = 0;
  std::optional<AudioClip> clip_;
  juce::String uploadId_;  // "" once spent

  std::unique_ptr<Panel> panel_;

  JUCE_DECLARE_WEAK_REFERENCEABLE(AudioSearchModal)
};

}  // namespace t3k::ui
