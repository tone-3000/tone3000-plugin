#pragma once
#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <array>
#include <memory>
#include <optional>
#include <vector>

struct PresetScene;

// Scenes are immutable. Hundreds of knob edits share the same four settings
// snapshots rather than serializing all four into every undo entry.
struct SceneBank {
  std::array<std::shared_ptr<const PresetScene>, 4> slots;
  int active = -1;
  bool hasMonoPre() const;
};

/**
 * Bounded undo/redo history of chain snapshots.
 *
 * Ownership/threading: owned by the processor and only touched while
 * `chainMutex` is held, so it needs no locking of its own. Entries hold
 * settings (tone JSON + params, never model bytes) and the shared scenes.
 *
 * Undo model: mutators push the *pre-mutation* snapshot. Undo hands back the
 * top entry and stores the caller's current snapshot on the redo stack; redo
 * mirrors it. A new push clears the redo stack (branching discards the
 * redoable future, like every editor).
 *
 * Coalescing: continuous gestures (knob and EQ-dot drags) arrive as dozens of
 * mutations per second. Each passes a stable key ("param:<blockId>:<name>");
 * while the top undo entry carries the same key and keeps being touched
 * within the window, no new entry is pushed: one gesture, one undo step.
 * Structural edits pass an empty key and always push.
 */
class ChainHistory {
public:
  struct State {
    juce::ValueTree chain;
    SceneBank scenes;
    juce::ValueTree params{};  // only scene recalls also undo the faceplate
    std::optional<int> displacedInputMode{};  // local I/O, never part of a scene or preset
  };
private:
  struct Entry {
    State state;
    juce::String key;          // coalesce key ("" = never coalesce)
    juce::int64 lastTouchMs;   // last time this gesture touched the entry
  };

public:
  // Live recalls can discard many previous edits at once. Let the caller
  // release those snapshots after unlocking the audio graph.
  struct Retired {
    std::vector<Entry> redo;
    State oldest;
  };

  static constexpr size_t kMaxDepth = 64;
  static constexpr juce::int64 kCoalesceWindowMs = 1500;

  ChainHistory() { undoStack.reserve(kMaxDepth + 1); }

  bool canUndo() const noexcept { return !undoStack.empty(); }
  bool canRedo() const noexcept { return !redoStack.empty(); }

  /** True when this mutation continues the gesture already captured on top of
      the undo stack; the caller should skip snapshotting entirely. */
  bool shouldCoalesce(const juce::String& key) {
    if (key.isEmpty() || undoStack.empty() || !redoStack.empty())
      return false;
    Entry& top = undoStack.back();
    const juce::int64 now = juce::Time::currentTimeMillis();
    if (top.key != key || now - top.lastTouchMs > kCoalesceWindowMs)
      return false;
    top.lastTouchMs = now;  // sliding window: the gesture is still going
    return true;
  }

  /** Push the pre-mutation snapshot. Clears the redo stack and trims the
      oldest entries beyond kMaxDepth. */
  void push(State preMutationState, const juce::String& key, Retired* retired = nullptr) {
    if (retired != nullptr)
      redoStack.swap(retired->redo);
    else
      redoStack.clear();
    undoStack.push_back({std::move(preMutationState), key, juce::Time::currentTimeMillis()});
    if (undoStack.size() > kMaxDepth) {
      if (retired != nullptr)
        retired->oldest = std::move(undoStack.front().state);
      undoStack.erase(undoStack.begin());
    }
  }

  /** Only call when canUndo(). Stores `currentState` for redo and returns the
      snapshot to restore. */
  State undo(State currentState) {
    if (!undoStack.back().state.params.isValid())
      currentState.params = {};
    redoStack.push_back({std::move(currentState), {}, 0});
    auto out = std::move(undoStack.back().state);
    undoStack.pop_back();
    return out;
  }

  /** Only call when canRedo(). Stores `currentState` for undo and returns the
      snapshot to restore. */
  State redo(State currentState) {
    if (!redoStack.back().state.params.isValid())
      currentState.params = {};
    undoStack.push_back({std::move(currentState), {}, 0});
    auto out = std::move(redoStack.back().state);
    redoStack.pop_back();
    return out;
  }

  // Immediately after a recall or redo. Record only the source that the
  // branch actually displaced this time, since the user can change it
  // between undo and redo without making another chain edit.
  void recordSceneInputChange(int before, int after) {
    if (before != after && undoStack.back().state.params.isValid())
      undoStack.back().state.displacedInputMode = before;
  }

  // Immediately after an undo: the feed it folded, for the redo that goes
  // back to the scene the user had left.
  void recordUndoneInputChange(int before, int after) {
    if (before != after && redoStack.back().state.params.isValid())
      redoStack.back().state.displacedInputMode = before;
  }

  // A local input selection overrides any earlier automatic branch folds,
  // even when the user explicitly picks the currently displayed Left input.
  void forgetDisplacedInputs() {
    for (auto& entry : undoStack)
      entry.state.displacedInputMode.reset();
    for (auto& entry : redoStack)
      entry.state.displacedInputMode.reset();
  }

  /** Drop everything (e.g. after a project/state load; undoing across it
      would resurrect a chain the user never saw in this session). */
  void clear() {
    undoStack.clear();
    redoStack.clear();
  }

private:
  std::vector<Entry> undoStack;
  std::vector<Entry> redoStack;
};
