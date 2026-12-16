#include "MidiMapper.h"

#include <algorithm>

MidiMapper::MidiMapper(juce::AudioProcessorValueTreeState& params) : parameters(params) {}

MidiMapper::~MidiMapper() {
  cancelPendingUpdate();
}

MidiMapper::BlockTarget MidiMapper::blockTargetFor(const juce::String& targetId) {
  const bool right = targetId.startsWith("rightBlock");
  const bool pedal = targetId.endsWith("Pedal");
  const int prefixLength = right ? 10 : 5;  // "rightBlock" / "block"
  if ((!right && !targetId.startsWith("block")) || (!pedal && !targetId.endsWith("Power")))
    return {};
  const auto middle = targetId.substring(prefixLength, targetId.length() - 5);
  if (middle.isEmpty() || middle.length() > 2 || !middle.containsOnly("0123456789"))
    return {};
  const int position = middle.getIntValue();  // 1-based in the id
  if (position < 1 || position > kPositionsPerLane)
    return {};
  return {position - 1, right, pedal};
}

//==============================================================================
// Audio thread

void MidiMapper::processMidi(const juce::MidiBuffer& midi) {
  if (midi.isEmpty())
    return;

  const juce::SpinLock::ScopedTryLockType tryLock(mapLock);
  if (!tryLock.isLocked())
    return;  // rare contended edit: drop one buffer of MIDI, never block audio

  const int channel = channelFilter.load(std::memory_order_relaxed);

  if (learnMode != LearnMode::off) {
    // Learn mode: capture the first eligible event and drive nothing. The
    // control being wiggled may already be mapped elsewhere, and jerking that
    // target mid-learn would be hostile.
    for (const auto metadata : midi) {
      if (metadata.numBytes != 3)
        continue;  // CC and note-on only; never copy a heap-backed SysEx
      const auto msg = metadata.getMessage();
      if (channel != 0 && msg.getChannel() != channel)
        continue;
      if (!msg.isController() && (learnMode == LearnMode::ccOnly || !msg.isNoteOn()))
        continue;
      learnMode = LearnMode::off;
      capturedSource = msg.isController() ? Source::cc : Source::note;
      capturedNumber = msg.isController() ? msg.getControllerNumber() : msg.getNoteNumber();
      triggerAsyncUpdate();
      break;
    }
    return;
  }

  for (const auto metadata : midi) {
    if (metadata.numBytes != 2 && metadata.numBytes != 3)
      continue;  // program changes, CCs and notes all fit inline
    const auto msg = metadata.getMessage();
    if (channel != 0 && msg.getChannel() != channel)
      continue;

    // Program changes switch presets: always live, no mapping needed.
    if (msg.isProgramChange()) {
      pendingProgram.store(msg.getProgramChangeNumber());
      triggerAsyncUpdate();
      continue;
    }

    if (metadata.numBytes != 3 || (!msg.isController() && !msg.isNoteOn()))
      continue;
    const auto source = msg.isController() ? Source::cc : Source::note;
    const int number = msg.isController() ? msg.getControllerNumber() : msg.getNoteNumber();
    for (auto& mapping : mappings)
      if (mapping.source == source && mapping.number == number)
        applyEvent(mapping, msg);
  }
}

std::span<const MidiMapper::PitchPedalMove> MidiMapper::takePitchPedalMoves() noexcept {
  const juce::SpinLock::ScopedTryLockType tryLock(mapLock);
  if (!tryLock.isLocked())
    return {};  // keep pending moves for the next render
  const std::span<const PitchPedalMove> moves{pedalMoves.data(), pedalMoveCount};
  // Map edits only remove pending moves. Once the count is zero the span
  // stays untouched until the audio thread next calls processMidi.
  pedalMoveCount = 0;
  return moves;
}

void MidiMapper::discardPendingPedals(const std::function<bool(const PitchPedalMove&)>& matches) {
  const juce::SpinLock::ScopedLockType lock(mapLock);
  auto* first = pedalMoves.data();
  pedalMoveCount = static_cast<size_t>(std::remove_if(first, first + pedalMoveCount, matches) - first);
}

void MidiMapper::discardPedalMove(int blockIndex, bool rightLane) noexcept {
  auto* end = pedalMoves.data() + pedalMoveCount;
  auto* prior = std::find_if(pedalMoves.data(), end, [&](const PitchPedalMove& move) {
    return move.blockIndex == blockIndex && move.rightLane == rightLane;
  });
  if (prior != end) {
    std::move(prior + 1, end, prior);
    --pedalMoveCount;
  }
}

void MidiMapper::applyEvent(Mapping& mapping, const juce::MidiMessage& msg) {
  const auto normalizedCc = [&] {
    return static_cast<float>(juce::jmin(127, msg.getControllerValue())) / 127.0f;
  };
  if (mapping.toggle && msg.isController()) {
    // Note-ons always fire. For CCs, detect a *press*: any value ≥ 64, or a
    // value < 64 that doesn't follow a ≥ 64 one from this control. A
    // momentary switch (127 then 0) still fires once per stomp (the 0 is
    // its release), while footswitches programmed to send only low values (a
    // common programmable-pedal setup) fire on every message instead of
    // being silently dropped by a plain ≥ 64 gate.
    const int value = msg.getControllerValue();
    const bool press = value >= 64 || mapping.lastCcValue < 64;
    mapping.lastCcValue = value;
    if (!press)
      return;
  }
  switch (mapping.kind) {
    case Kind::blockPedal: {
      // Keep just the final move per position in arrival order. Both lanes
      // can address the same shared block, so the latest of those must win.
      discardPedalMove(mapping.blockIndex, mapping.rightBlock);
      pedalMoves[pedalMoveCount++] = {mapping.blockIndex, mapping.rightBlock, normalizedCc()};
      return;
    }
    case Kind::blockPower:
      // Block enable is a locked, undoable chain edit, so hop to the message
      // thread. XOR keeps rapid double-stomps parity-correct if they land
      // before the async update runs.
      (mapping.rightBlock ? pendingRightBlockToggles : pendingBlockToggles)
          .fetch_xor(juce::uint64(1) << mapping.blockIndex);
      triggerAsyncUpdate();
      return;
    case Kind::stereoMode:
      // Same deferral as block powers; a flip counter's parity is the XOR
      // equivalent for a single toggle.
      pendingStereoToggles.fetch_add(1);
      triggerAsyncUpdate();
      return;
    case Kind::tuner:
      pendingTunerToggles.fetch_add(1);
      triggerAsyncUpdate();
      return;
    case Kind::presetStep:
      // Preset loads are heavyweight message-thread work; the signed sum
      // nets rapid prev/next stomps to the right landing spot.
      pendingPresetSteps.fetch_add(mapping.presetDelta);
      triggerAsyncUpdate();
      return;
    case Kind::parameter: {
      auto& param = *mapping.param;
      param.setValueNotifyingHost(mapping.toggle ? (param.getValue() < 0.5f ? 1.0f : 0.0f) : normalizedCc());
      return;
    }
  }
}

//==============================================================================
// Message thread

juce::var MidiMapper::getState() const {
  auto* obj = new juce::DynamicObject();
  juce::var state(obj);

  juce::Array<juce::var> list;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    obj->setProperty("channel", channelFilter.load());
    obj->setProperty("learnTargetId", learnMode != LearnMode::off ? learnTargetId : juce::String());
    for (const auto& mapping : mappings) {
      auto* m = new juce::DynamicObject();
      m->setProperty("targetId", mapping.targetId);
      m->setProperty("source", sourceToString(mapping.source));
      m->setProperty("number", mapping.number);
      list.add(juce::var(m));
    }
  }
  obj->setProperty("mappings", list);
  return state;
}

void MidiMapper::setChannelFilter(int channel) {
  channelFilter.store(juce::jlimit(0, 16, channel));
  notifyChanged();
}

void MidiMapper::startLearn(const juce::String& targetId) {
  if (!isValidTarget(targetId))
    return;
  const auto mode = blockTargetFor(targetId).pedal ? LearnMode::ccOnly : LearnMode::any;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    capturedNumber = -1;
    learnTargetId = targetId;
    learnMode = mode;
  }
  notifyChanged();
}

void MidiMapper::clearLearn() {
  learnMode = LearnMode::off;
  capturedNumber = -1;
  learnTargetId.clear();
}

void MidiMapper::cancelLearn() {
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    clearLearn();
  }
  notifyChanged();
}

bool MidiMapper::eraseMappingAndPendingMoves(const juce::String& targetId) {
  if (std::erase_if(mappings, [&](const Mapping& m) { return m.targetId == targetId; }) == 0)
    return false;
  if (const auto block = blockTargetFor(targetId); block.pedal)
    discardPedalMove(block.index, block.right);
  return true;
}

bool MidiMapper::removeMapping(const juce::String& targetId) {
  bool removed = false;
  bool cancelled = false;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    removed = eraseMappingAndPendingMoves(targetId);
    if (learnTargetId == targetId && targetId.isNotEmpty()) {
      clearLearn();
      cancelled = true;
    }
  }
  if (removed || cancelled)
    notifyChanged();
  return removed;
}

bool MidiMapper::setCcMapping(const juce::String& targetId, int ccNumber) {
  if (!isValidTarget(targetId) || ccNumber < 0 || ccNumber > 127)
    return false;
  auto mapping = makeMapping(targetId, Source::cc, ccNumber);
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    eraseMappingAndPendingMoves(targetId);
    mappings.push_back(std::move(mapping));
    // Typing supersedes a listen or a pending capture for this target only.
    if (learnTargetId == targetId)
      clearLearn();
  }
  notifyChanged();
  return true;
}

MidiMapper::Mapping MidiMapper::makeMapping(const juce::String& targetId, Source source,
                                            int number) const {
  const auto block = blockTargetFor(targetId);
  const int presetDelta = targetId == kPresetNextTarget   ? 1
                          : targetId == kPresetPrevTarget ? -1
                                                          : 0;
  const Kind kind = presetDelta != 0          ? Kind::presetStep
                    : targetId == kStereoTarget ? Kind::stereoMode
                    : targetId == kTunerTarget  ? Kind::tuner
                    : block.pedal               ? Kind::blockPedal
                    : block.index >= 0          ? Kind::blockPower
                                                : Kind::parameter;
  auto* param = kind == Kind::parameter ? parameters.getParameter(targetId) : nullptr;
  jassert(kind != Kind::parameter || param != nullptr);  // callers validate the id first
  const bool toggle = (kind != Kind::parameter && kind != Kind::blockPedal) || source == Source::note ||
                      (param != nullptr && param->isBoolean());
  return {targetId, kind, param, block.index, block.right, presetDelta, source, number, toggle};
}

void MidiMapper::notifyChanged() {
  mapDirty.store(true);
  triggerAsyncUpdate();
}

void MidiMapper::handleAsyncUpdate() {
  // 1. Commit a pending learn capture.
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    if (capturedNumber >= 0) {
      auto mapping = makeMapping(learnTargetId, capturedSource, capturedNumber);
      eraseMappingAndPendingMoves(learnTargetId);
      mappings.push_back(std::move(mapping));
      clearLearn();
      mapDirty.store(true);
    }
  }

  // 2. Deliver deferred performance events (presets, block powers).
  const int program = pendingProgram.exchange(-1);
  if (program >= 0 && onProgramChange)
    onProgramChange(program);

  auto toggles = pendingBlockToggles.exchange(0);
  for (int index = 0; toggles != 0; ++index, toggles >>= 1)
    if ((toggles & 1) != 0 && onBlockPowerToggle)
      onBlockPowerToggle(index, false);

  auto rightToggles = pendingRightBlockToggles.exchange(0);
  for (int index = 0; rightToggles != 0; ++index, rightToggles >>= 1)
    if ((rightToggles & 1) != 0 && onBlockPowerToggle)
      onBlockPowerToggle(index, true);

  if (pendingStereoToggles.exchange(0) % 2 != 0 && onStereoToggle)
    onStereoToggle();

  if (pendingTunerToggles.exchange(0) % 2 != 0 && onTunerToggle)
    onTunerToggle();

  if (const int steps = pendingPresetSteps.exchange(0); steps != 0 && onPresetStep)
    onPresetStep(steps);

  // 3. Tell the UI, but only when the map/learn state actually moved;
  //    performance events alone shouldn't cause settings re-pulls.
  if (mapDirty.exchange(false) && onChanged)
    onChanged();
}

//==============================================================================
// Plugin state

juce::ValueTree MidiMapper::toValueTree() const {
  juce::ValueTree tree("MidiMappings");

  const juce::SpinLock::ScopedLockType lock(mapLock);
  tree.setProperty("channel", channelFilter.load(), nullptr);
  for (const auto& mapping : mappings) {
    juce::ValueTree child("Mapping");
    child.setProperty("targetId", mapping.targetId, nullptr);
    child.setProperty("source", sourceToString(mapping.source), nullptr);
    child.setProperty("number", mapping.number, nullptr);
    tree.appendChild(child, nullptr);
  }
  return tree;
}

void MidiMapper::restoreFromValueTree(const juce::ValueTree& tree) {
  std::vector<Mapping> restored;
  int channel = 0;

  if (tree.hasType("MidiMappings")) {
    channel = juce::jlimit(0, 16, static_cast<int>(tree.getProperty("channel", 0)));
    for (const auto& child : tree) {
      if (!child.hasType("Mapping"))
        continue;
      const auto targetId = child.getProperty("targetId").toString();
      const auto source = sourceFromString(child.getProperty("source").toString());
      if (!isValidTarget(targetId, source))
        continue;  // unknown/renamed target in an old project: drop it
      restored.push_back(makeMapping(targetId, source, static_cast<int>(child.getProperty("number", 0))));
    }
  }

  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    clearLearn();
    pedalMoveCount = 0;
    channelFilter.store(channel);
    mappings = std::move(restored);
  }
  notifyChanged();
}
