#include "MidiMapper.h"

#include <algorithm>

MidiMapper::MidiMapper(juce::AudioProcessorValueTreeState& params) : parameters(params) {}

MidiMapper::~MidiMapper() {
  cancelPendingUpdate();
}

MidiMapper::BlockPowerTarget MidiMapper::blockPowerTargetFor(const juce::String& targetId) {
  const bool right = targetId.startsWith("rightBlock");
  const int prefixLength = right ? 10 : 5;  // "rightBlock" / "block"
  if ((!right && !targetId.startsWith("block")) || !targetId.endsWith("Power"))
    return {};
  const auto middle = targetId.substring(prefixLength, targetId.length() - 5);
  if (middle.isEmpty() || !middle.containsOnly("0123456789"))
    return {};
  const int position = middle.getIntValue();  // 1-based in the id
  if (position < 1 || position > 64)
    return {};
  return {position - 1, right};
}

//==============================================================================
// Audio thread

void MidiMapper::processMidi(const juce::MidiBuffer& midi) {
  if (midi.isEmpty())
    return;

  const juce::SpinLock::ScopedTryLockType tryLock(mapLock);
  if (!tryLock.isLocked())
    return;  // rare contended edit: drop one buffer of MIDI, never block audio

  const bool learning = learnTargetId.isNotEmpty() && capturedNumber < 0;
  const bool offline = parameters.processor.isNonRealtime();
  for (const auto metadata : midi) {
    const auto msg = metadata.getMessage();
    if (channelFilter != 0 && msg.getChannel() != channelFilter)
      continue;

    // Program changes switch presets: always live, no mapping needed.
    if (!learning && msg.isProgramChange()) {
      pendingProgram.store(msg.getProgramChangeNumber());
      triggerAsyncUpdate();
      continue;
    }

    if (!msg.isController() && !msg.isNoteOn())
      continue;
    const auto source = msg.isController() ? Source::cc : Source::note;
    const int number = msg.isController() ? msg.getControllerNumber() : msg.getNoteNumber();
    if (!juce::isPositiveAndBelow(number, 128))
      continue;

    // A bounce must neither operate the live recorder nor change its pedal state.
    bool rising = true;
    if (!offline && msg.isController()) {
      auto& held = recorderPressValues[static_cast<size_t>(number)][static_cast<size_t>(msg.getChannel() - 1)];
      const auto value = static_cast<juce::uint8>(msg.getControllerValue());
      rising = value >= 64 && (held == 0 || value == held);
      if (value < 64)
        held = 0;
      else
        held = rising ? value : kMovingCc;
    }

    // Capture the first event and drive nothing. Still track releases in
    // this buffer so learning a pedal never consumes the next actual press.
    if (learning) {
      if (capturedNumber < 0) {
        capturedSource = source;
        capturedNumber = number;
        triggerAsyncUpdate();
      }
      continue;
    }
    for (auto& mapping : mappings) {
      if (mapping.source != source || mapping.number != number) continue;
      if (offline && (mapping.kind == Kind::recorderStart || mapping.kind == Kind::recorderSave))
        continue;
      applyEvent(mapping, msg, rising);
    }
  }
}

void MidiMapper::applyEvent(Mapping& mapping, const juce::MidiMessage& msg, bool rising) {
  if (mapping.toggle) {
    // Note-ons always fire. For CCs, detect a *press*: any value ≥ 64, or a
    // value < 64 that doesn't follow a ≥ 64 one from this control. A
    // momentary switch (127 then 0) still fires once per stomp (the 0 is
    // its release), while footswitches programmed to send only low values (a
    // common programmable-pedal setup) fire on every message instead of
    // being silently dropped by a plain ≥ 64 gate.
    if (msg.isController()) {
      const int value = msg.getControllerValue();
      const bool press = value >= 64 || mapping.lastCcValue < 64;
      mapping.lastCcValue = value;
      if (!press)
        return;
    }
    switch (mapping.kind) {
      case Kind::recorderStart:
      case Kind::recorderSave:
        if (rising && (pendingRecorder.count == 0 ||
                       (pendingRecorder.count == 1 && pendingRecorder.actions[0] != mapping.kind))) {
          pendingRecorder.actions[pendingRecorder.count++] = mapping.kind;
          triggerAsyncUpdate();
        }
        return;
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
        param.setValueNotifyingHost(param.getValue() < 0.5f ? 1.0f : 0.0f);
        return;
      }
    }
    return;
  }

  mapping.param->setValueNotifyingHost(static_cast<float>(msg.getControllerValue()) / 127.0f);
}

//==============================================================================
// Message thread

juce::var MidiMapper::getState() const {
  auto* obj = new juce::DynamicObject();
  juce::var state(obj);

  juce::Array<juce::var> list;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    obj->setProperty("channel", channelFilter);
    obj->setProperty("learnTargetId", capturedNumber < 0 ? learnTargetId : juce::String());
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
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    channel = juce::jlimit(0, 16, channel);
    if (channel != channelFilter) {
      channelFilter = channel;
      recorderPressValues = {};
    }
  }
  notifyChanged();
}

void MidiMapper::startLearn(const juce::String& targetId) {
  if (!isValidTarget(targetId))
    return;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    capturedNumber = -1;
    learnTargetId = targetId;
  }
  notifyChanged();
}

void MidiMapper::cancelLearn() {
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    capturedNumber = -1;
    learnTargetId.clear();
  }
  notifyChanged();
}

bool MidiMapper::removeMapping(const juce::String& targetId) {
  bool removed = false;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    const auto before = mappings.size();
    std::erase_if(mappings, [&](const Mapping& m) { return m.targetId == targetId; });
    removed = mappings.size() != before;
  }
  if (removed)
    notifyChanged();
  return removed;
}

bool MidiMapper::setCcMapping(const juce::String& targetId, int ccNumber) {
  if (!isValidTarget(targetId) || ccNumber < 0 || ccNumber > 127)
    return false;
  auto mapping = makeMapping(targetId, Source::cc, ccNumber);
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    std::erase_if(mappings, [&](const Mapping& m) { return m.targetId == targetId; });
    mappings.push_back(std::move(mapping));
    // Typing supersedes a listen on the same target, including a capture
    // already waiting for its async commit.
    if (learnTargetId == targetId) {
      capturedNumber = -1;
      learnTargetId.clear();
    }
  }
  notifyChanged();
  return true;
}

MidiMapper::Mapping MidiMapper::makeMapping(const juce::String& targetId, Source source,
                                            int number) const {
  const auto block = blockPowerTargetFor(targetId);
  const int presetDelta = targetId == kPresetNextTarget   ? 1
                          : targetId == kPresetPrevTarget ? -1
                                                          : 0;
  const Kind kind = presetDelta != 0                  ? Kind::presetStep
                    : targetId == kStereoTarget        ? Kind::stereoMode
                    : targetId == kTunerTarget         ? Kind::tuner
                    : targetId == kRecorderStartTarget ? Kind::recorderStart
                    : targetId == kRecorderSaveTarget  ? Kind::recorderSave
                    : block.index >= 0                 ? Kind::blockPower
                                                       : Kind::parameter;
  auto* param = kind == Kind::parameter ? parameters.getParameter(targetId) : nullptr;
  jassert(kind != Kind::parameter || param != nullptr);  // callers validate the id first
  const bool toggle = kind != Kind::parameter || source == Source::note ||
                      (param != nullptr && param->isBoolean());
  return {targetId, kind, param, block.index, block.right, presetDelta, source, number, toggle};
}

void MidiMapper::notifyChanged() {
  mapDirty.store(true);
  triggerAsyncUpdate();
}

void MidiMapper::setRecorderCallbacks(std::function<void()> start, std::function<void()> save) {
  onRecorderStart = std::move(start);
  onRecorderSave = std::move(save);
  const juce::SpinLock::ScopedLockType lock(mapLock);
  pendingRecorder = {};
}

void MidiMapper::handleAsyncUpdate() {
  // 1. Commit a pending learn capture.
  RecorderCommands recorder;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    if (capturedNumber >= 0) {
      auto mapping = makeMapping(learnTargetId, capturedSource, capturedNumber);
      std::erase_if(mappings, [&](const Mapping& m) { return m.targetId == learnTargetId; });
      mappings.push_back(std::move(mapping));
      capturedNumber = -1;
      learnTargetId.clear();
      mapDirty.store(true);
    }
    std::swap(recorder, pendingRecorder);
  }

  // 2. Deliver deferred performance events outside the map lock.
  for (int i = 0; i < recorder.count; ++i) {
    const auto& action =
        recorder.actions[i] == Kind::recorderStart ? onRecorderStart : onRecorderSave;
    if (action)
      action();
  }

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
  tree.setProperty("channel", channelFilter, nullptr);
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
      if (!isValidTarget(targetId))
        continue;  // unknown/renamed target in an old project: drop it
      const auto source = child.getProperty("source").toString();
      const auto number = child.getProperty("number");
      if ((source != "cc" && source != "note") || !number.isInt() ||
          !juce::isPositiveAndBelow(static_cast<int>(number), 128))
        continue;
      if (std::any_of(restored.begin(), restored.end(),
                      [&](const Mapping& m) { return m.targetId == targetId; }))
        continue;  // one source per target, as in the settings UI
      restored.push_back(makeMapping(targetId, source == "note" ? Source::note : Source::cc,
                                     static_cast<int>(number)));
    }
  }

  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    channelFilter = channel;
    recorderPressValues = {};
    pendingRecorder = {};
    learnTargetId.clear();
    capturedNumber = -1;
    mappings = std::move(restored);
  }
  notifyChanged();
}
