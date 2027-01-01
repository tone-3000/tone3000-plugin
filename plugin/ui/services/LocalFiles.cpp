#include "LocalFiles.h"

namespace t3k::ui {

LocalFiles::LocalFiles(ChainStore& chain, Toast& toast) : chain_(chain), toast_(toast) {}

// Destroying the chooser dismisses the dialog; its callback never fires.
LocalFiles::~LocalFiles() = default;

void LocalFiles::report(const juce::String& error) {
  if (error.isNotEmpty()) toast_.show(error);
}

void LocalFiles::drop(const std::string& targetBlockId, const juce::StringArray& paths) {
  if (paths.isEmpty()) return;
  report(chain_.loadLocalTonePath(juce::File(paths[0]), targetBlockId));
}

void LocalFiles::pick(const std::string& targetBlockId, Kind kind, juce::Component& from) {
  if (chooser_ != nullptr) return;
  if (reading_) {
    toast_.show("Still reading files...");
    return;
  }
  const bool folder = kind == Kind::folder;
  const bool cabB = kind == Kind::cabB;
  const juce::String pattern = cabB ? "*.wav" : "*.nam;*.wav";

  auto loadCab = cabB ? chain_.cabBLoader(targetBlockId) : Backend::CabBLoader{};
  if (cabB && !loadCab) {
    report("Wait for the rig to load and try again.");
    return;
  }
#if JUCE_IOS || JUCE_ANDROID
  auto target = cabB ? Backend::LocalToneLoader{} : chain_.localToneLoader(targetBlockId);
  if (!cabB && !target) {
    report("Wait for the rig to load and try again.");
    return;
  }
  // iOS and Android have no usable folder route: the document picker's
  // folder URLs (security scoped on iOS, SAF tree URIs on Android) can't be
  // enumerated, so "Load Folder" asks for the
  // files themselves and the same many-models-at-once path runs on them.
  //
  // An app extension (the AUv3) may not open a window of its own, so JUCE
  // presents the picker over a parent component there (and refuses, with
  // nothing shown, without one). The app presents it parentless and full
  // screen.
  juce::Component* parent = juce::SystemStats::isRunningInAppExtensionSandbox() ? from.getTopLevelComponent() : nullptr;
  // Android maps the pair to WAV only. Let the loader validate both formats.
#if JUCE_ANDROID
  constexpr auto filter = "*";
#else
  constexpr auto filter = "*.nam;*.wav";
#endif
  chooser_ = std::make_unique<juce::FileChooser>(folder ? "Load Files" : "Load File", juce::File{},
                                                 cabB ? pattern : juce::String(filter), true, false, parent);
  const int flags = juce::FileBrowserComponent::openMode |
                    juce::FileBrowserComponent::canSelectFiles |
                    (folder ? juce::FileBrowserComponent::canSelectMultipleItems : 0);
#else
  juce::ignoreUnused(from);
  const auto& target = targetBlockId;
  chooser_ = std::make_unique<juce::FileChooser>(folder ? "Load Folder" : "Load File", juce::File{},
                                                 folder ? juce::String("*") : pattern);
  const int flags = juce::FileBrowserComponent::openMode |
                    (folder ? juce::FileBrowserComponent::canSelectDirectories
                            : juce::FileBrowserComponent::canSelectFiles);
#endif

  juce::WeakReference<LocalFiles> self(this);
  juce::Component::SafePointer<juce::Component> returnFocus(juce::Component::getCurrentlyFocusedComponent());
  chooser_->launchAsync(flags, [self, returnFocus, loadCab, target](const juce::FileChooser& chooser) {
    if (self == nullptr) return;
    // Release the chooser once its callback unwinds (it is the caller).
    juce::MessageManager::callAsync([self, returnFocus] {
      if (self == nullptr) return;
      self->chooser_.reset();
      if (returnFocus != nullptr && returnFocus->isShowing() && returnFocus->getWantsKeyboardFocus())
        returnFocus->grabKeyboardFocus();
    });
    if (loadCab) {
      const auto results = chooser.getURLResults();
      if (!results.isEmpty() && !loadCab(results.getReference(0)))
        self->report("Could not load B. Choose a WAV for the current cab.");
      return;
    }
#if JUCE_IOS || JUCE_ANDROID
    // URL results, not paths: the picked files live outside the sandbox and
    // are only readable through the security scope JUCE bookmarked (iOS) or
    // the content:// URI the picker granted (Android).
    const auto results = chooser.getURLResults();
    if (results.isEmpty()) return;
    self->reading_ = true;
#if JUCE_ANDROID
    self->toast_.show("Reading files...");
#endif
    target(results, [self](const juce::var& result) {
      if (self == nullptr) return;
      self->reading_ = false;
      self->chain_.refresh();
      if (self != nullptr) self->report(ChainStore::localLoadResult(result));
    });
#else
    const auto results = chooser.getResults();
    if (results.isEmpty()) return;
    self->report(self->chain_.loadLocalTonePath(results.getReference(0), target));
#endif
  });
}

}  // namespace t3k::ui
