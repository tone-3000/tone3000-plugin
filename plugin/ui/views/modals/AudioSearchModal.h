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
// The default search hands the vector to the tone browser. Advanced can
// focus a clip locally before upload or use the vector to suggest rigs.
// A rig always goes through review before it can replace the chain.
//
// Drop a file on the picker or directly on the signed-in tone browser to
// start an upload. A search or a rig review in progress ignores drops.
#pragma once

#include <functional>
#include <memory>
#include <optional>

#include "core/AsyncScope.h"
#include "model/AudioSearch.h"
#include "services/AudioClip.h"
#include "services/SearchRig.h"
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
  // The user approved a rig and it has finished loading.
  std::function<void()> onRigLoaded;

  bool isInterestedInFileDrag(const juce::StringArray&) override;
  void fileDragEnter(const juce::StringArray&, int, int) override { setDragOver(true); }
  void fileDragExit(const juce::StringArray&) override { setDragOver(false); }
  void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
  class Panel;
  enum class Stage { empty, uploading, ready, searching, review, applying };

  void dismiss();
  void browse();
  // Convert and stage a picked or dropped file.
  void take(const juce::URL& file);
  void stage(std::function<void(float)> progress, std::function<void(Result<juce::String>)> done);
  void search();
  void embed();
  void showResults();
  void applyRig();
  void setStage(Stage stage, juce::String error = {});
  void setDragOver(bool over);

  Services& services_;
  AudioClipLoader loader_;
  SearchRig rig_;
  AsyncScope scope_;  // the file in hand: a newer one orphans the old one's replies
  std::unique_ptr<juce::FileChooser> chooser_;

  Stage stage_ = Stage::empty;
  juce::String error_;
  juce::URL source_;
  InstrumentFocus focus_ = InstrumentFocus::fullMix;
  bool wholeRig_ = false, compare_ = false;
  int selected_ = -1;
  bool dragOver_ = false;
  juce::String pendingName_;  // while uploading
  float progress_ = 0;
  std::optional<AudioClip> clip_;
  juce::String uploadId_;  // "" once spent
  juce::var embedding_;  // reusable when returning from rig review

  std::unique_ptr<Panel> panel_;

  JUCE_DECLARE_WEAK_REFERENCEABLE(AudioSearchModal)
};

}  // namespace t3k::ui
