#include "MidiMapper.h"

#include <utility>

// Audio inserts may receive parameter automation without any MIDI buffer.
// Off is distinct from 0 so an untouched lane cannot select the first preset
// or move a mapped gain. The host owns the curves. Remember the last
// host values so restoring a project won't replay a switch press.
class MidiMapper::AutomationLane final : public juce::AudioParameterInt {
public:
  AutomationLane(juce::ParameterID id, const juce::String& name, std::atomic<bool>& dirty)
      : AudioParameterInt(id, name, -1, 127, -1,
                          juce::AudioParameterIntAttributes()
                              .withStringFromValueFunction([](int v, int) {
                                return v < 0 ? juce::String("Off") : juce::String(v);
                              })
                              .withValueFromStringFunction([](const juce::String& s) {
                                return s.trim().equalsIgnoreCase("Off") ? -1 : s.getIntValue();
                              })),
        changed(dirty) {}

  bool isDiscrete() const override { return true; }
  void valueChanged(int) override { changed.store(true); }

  // Under mapLock. Hosts may resend a constant value every callback.
  int take(bool& press) {
    const int value = get();
    press = previous < 64 && value >= 64;
    return std::exchange(previous, value) == value ? -1 : value;
  }
  void save(juce::ValueTree& tree) const {
    // CLAP can flush parameters and request a snapshot before processBlock.
    if (const int value = get(); value >= 0) tree.setProperty(paramID, value, nullptr);
  }
  void restore(const juce::ValueTree& tree) {
    const auto value = tree.getProperty(paramID);
    previous = value.isInt() && juce::isPositiveAndBelow(static_cast<int>(value), 128)
                   ? static_cast<int>(value) : -1;
    static_cast<juce::RangedAudioParameter&>(*this).setValue(convertTo0to1(static_cast<float>(previous)));
  }

private:
  std::atomic<bool>& changed;
  int previous = -1;
};

MidiMapper::MidiMapper(juce::AudioProcessorValueTreeState& params) : parameters(params) {}

void MidiMapper::installBlockParameters(juce::AudioProcessor& owner) {
  using namespace t3k::expression;
  for (const bool right : {false, true})
    for (int i = 0; i < kPositions; ++i)
      for (const auto control : {input, mix, output}) {
        auto* parameter = new Parameter(right, i, control, advanced);
        slots[static_cast<size_t>(right)][static_cast<size_t>(i)][control] = parameter;
        owner.addParameter(parameter);
      }
  // Append after the original 72 expression parameters. AU version hints
  // 60..131 and the corresponding host parameter order must stay stable.
  for (const bool right : {false, true})
    for (int i = 0; i < kPositions; ++i) {
      auto* power = new PowerParameter(right, i, powerDirty);
      powers[static_cast<size_t>(right)][static_cast<size_t>(i)] = power;
      owner.addParameter(power);
    }

  programLane = new AutomationLane({"midiProgram", 156}, "MIDI Program", automationDirty);
  owner.addParameter(programLane);
  auto group = std::make_unique<juce::AudioProcessorParameterGroup>("midiCC", "MIDI CC", " ");
  for (int i = 0; i < 128; ++i) {
    auto lane = std::make_unique<AutomationLane>(juce::ParameterID{"midiCC" + juce::String(i), 157 + i},
                                                  "MIDI CC " + juce::String(i), automationDirty);
    ccLanes[static_cast<size_t>(i)] = lane.get();
    group->addChild(std::move(lane));
  }
  owner.addParameterGroup(std::move(group));
  // A mapping has one source per target and produces at most one write per buffer.
  automationWrites.reserve(static_cast<size_t>(owner.getParameters().size()));
}

juce::RangedAudioParameter* MidiMapper::blockParameter(const juce::String& id) const {
  for (const auto& side : slots)
    for (const auto& slot : side)
      for (auto* p : slot)
        if (p != nullptr && p->paramID == id) return p;
  return nullptr;
}

void MidiMapper::setAdvanced(bool enabled) {
  advanced.store(enabled);
  if (!enabled) {
    for (const auto& side : slots)
      for (const auto& slot : side)
        for (auto* p : slot)
          if (p != nullptr) p->discard();
    if (blockParameter(learnTargetId) != nullptr) cancelLearn();
  }
  notifyChanged();
}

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
  if (midi.isEmpty() && !automationDirty.load())
    return;

  const int channel = channelFilter.load(std::memory_order_relaxed);

  if (automationDirty.load()) {
    {
      const juce::SpinLock::ScopedTryLockType lock(mapLock);
      if (lock.isLocked() && automationDirty.exchange(false))
        processAutomation();
    }
    // A listener can synchronously ask for a project snapshot.
    for (const auto& write : automationWrites)
      write.target->setValueNotifyingHost(write.value);
    automationWrites.clear();
  }
  if (midi.isEmpty()) return;

  if (learnArmed.load(std::memory_order_relaxed)) {
    // Learn mode: capture the first eligible event and drive nothing. The
    // control being wiggled may already be mapped elsewhere, and jerking that
    // target mid-learn would be hostile.
    for (const auto metadata : midi) {
      const auto msg = metadata.getMessage();
      if (channel != 0 && msg.getChannel() != channel)
        continue;
      if (!msg.isController() && !msg.isNoteOn())
        continue;
      if (!learnArmed.exchange(false))
        break;  // another callback captured first
      capturedSource.store(static_cast<int>(msg.isController() ? Source::cc : Source::note));
      capturedNumber.store(msg.isController() ? msg.getControllerNumber() : msg.getNoteNumber());
      triggerAsyncUpdate();
      break;
    }
    return;
  }

  const juce::SpinLock::ScopedTryLockType tryLock(mapLock);
  if (!tryLock.isLocked())
    return;  // rare contended edit: drop one buffer of MIDI, never block audio

  for (const auto metadata : midi) {
    const auto msg = metadata.getMessage();
    if (channel != 0 && msg.getChannel() != channel)
      continue;

    // Program changes switch presets: always live, no mapping needed.
    if (msg.isProgramChange()) {
      pendingProgram.store(msg.getProgramChangeNumber());
      triggerAsyncUpdate();
      continue;
    }

    if (!msg.isController() && !msg.isNoteOn())
      continue;
    const auto source = msg.isController() ? Source::cc : Source::note;
    const int number = msg.isController() ? msg.getControllerNumber() : msg.getNoteNumber();
    for (auto& mapping : mappings)
      if (mapping.source == source && mapping.number == number)
        applyEvent(mapping, msg.isController() ? msg.getControllerValue() : 0);
  }
}

void MidiMapper::processAutomation() {
  // Automation has no MIDI channel and must never complete MIDI Learn.
  bool press = false;
  if (const int program = programLane->take(press); program >= 0) {
    pendingProgram.store(program);
    triggerAsyncUpdate();
  }
  for (size_t i = 0; i < ccLanes.size(); ++i) {
    const int value = ccLanes[i]->take(press);
    if (value < 0) continue;
    for (auto& mapping : mappings)
      if (mapping.source == Source::cc && mapping.number == static_cast<int>(i) &&
          (mapping.param == nullptr || mapping.param->isAutomatable()) &&
          (!mapping.toggle || press))
        applyEvent(mapping, value, true);
  }
}

void MidiMapper::applyEvent(Mapping& mapping, int ccValue, bool fromHost) {
  // A disabled expression mapping must never send an unrestricted sweep
  // to a gain control the user deliberately limited.
  if (!advanced.load() && (mapping.positional || mapping.start != 0 || mapping.end != 100))
    return;
  const auto write = [&](float value) {
    if (!fromHost)
      mapping.param->setValueNotifyingHost(value);
    else if (automationWrites.size() < automationWrites.capacity())
      automationWrites.push_back({mapping.param, value});
  };
  if (mapping.toggle) {
    // Note-ons always fire. For CCs, detect a *press*: any value ≥ 64, or a
    // value < 64 that doesn't follow a ≥ 64 one from this control. A
    // momentary switch (127 then 0) still fires once per stomp (the 0 is
    // its release), while footswitches programmed to send only low values (a
    // common programmable-pedal setup) fire on every message instead of
    // being silently dropped by a plain ≥ 64 gate.
    if (!fromHost && mapping.source == Source::cc) {
      const bool press = ccValue >= 64 || mapping.lastCcValue < 64;
      mapping.lastCcValue = ccValue;
      if (!press)
        return;
    }
    switch (mapping.kind) {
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
        write(param.getValue() < 0.5f ? 1.0f : 0.0f);
        return;
      }
    }
    return;
  }

  const float travel = static_cast<float>(ccValue) / 127.0f;
  const float value = mapping.start == 0 && mapping.end == 100
                          ? travel
                          : (static_cast<float>(mapping.start) +
                             travel * static_cast<float>(mapping.end - mapping.start)) / 100.0f;
  write(value);
}

//==============================================================================
// Message thread

juce::var MidiMapper::getState() const {
  auto* obj = new juce::DynamicObject();
  juce::var state(obj);

  obj->setProperty("channel", channelFilter.load());
  obj->setProperty("advanced", advanced.load());
  obj->setProperty("learnTargetId", learnArmed.load() ? learnTargetId : juce::String());

  juce::Array<juce::var> list;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    for (const auto& mapping : mappings) {
      auto* m = new juce::DynamicObject();
      m->setProperty("targetId", mapping.targetId);
      m->setProperty("source", sourceToString(mapping.source));
      m->setProperty("number", mapping.number);
      m->setProperty("start", mapping.start);
      m->setProperty("end", mapping.end);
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
  if (!isValidTarget(targetId) || (!advanced.load() && blockParameter(targetId) != nullptr))
    return;
  learnArmed.store(false);  // quiesce the audio thread while re-targeting
  capturedNumber.store(-1);
  learnTargetId = targetId;
  learnArmed.store(true);
  notifyChanged();
}

void MidiMapper::cancelLearn() {
  learnArmed.store(false);
  capturedNumber.store(-1);
  learnTargetId.clear();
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
  if (!advanced.load() && blockParameter(targetId) != nullptr) return false;
  replaceMapping(makeMapping(targetId, Source::cc, ccNumber), true);
  return true;
}

bool MidiMapper::setExpression(const juce::String& targetId, int ccNumber, int start, int end) {
  if (!advanced.load() || !isValidTarget(targetId) || ccNumber < 0 || ccNumber > 127 ||
      start < 0 || start > 100 || end < 0 || end > 100)
    return false;
  auto mapping = makeMapping(targetId, Source::cc, ccNumber);
  if (mapping.toggle || !mapping.param->isAutomatable()) return false;
  mapping.start = start;
  mapping.end = end;
  replaceMapping(std::move(mapping), false);
  return true;
}

void MidiMapper::replaceMapping(Mapping mapping, bool preserveRange) {
  const auto targetId = mapping.targetId;
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    std::erase_if(mappings, [&](const Mapping& m) {
      if (m.targetId != targetId) return false;
      if (preserveRange && !mapping.toggle) {
        mapping.start = m.start;
        mapping.end = m.end;
      }
      return true;
    });
    mappings.push_back(std::move(mapping));
  }
  // Typing supersedes a listen on the same target, including a capture
  // already waiting for its async commit; a learn armed for another target
  // keeps listening.
  if (learnTargetId == targetId) {
    learnArmed.store(false);
    capturedNumber.store(-1);
    learnTargetId.clear();
  }
  notifyChanged();
}

MidiMapper::Mapping MidiMapper::makeMapping(const juce::String& targetId, Source source,
                                            int number) const {
  const auto block = blockPowerTargetFor(targetId);
  const int presetDelta = targetId == kPresetNextTarget   ? 1
                          : targetId == kPresetPrevTarget ? -1
                                                          : 0;
  const Kind kind = presetDelta != 0          ? Kind::presetStep
                    : targetId == kStereoTarget ? Kind::stereoMode
                    : targetId == kTunerTarget  ? Kind::tuner
                    : block.index >= 0          ? Kind::blockPower
                                                : Kind::parameter;
  auto* param = kind == Kind::parameter ? parameters.getParameter(targetId) : nullptr;
  const bool positional = kind == Kind::parameter && param == nullptr;
  if (positional) param = blockParameter(targetId);
  jassert(kind != Kind::parameter || param != nullptr);  // callers validate the id first
  const bool toggle = kind != Kind::parameter || source == Source::note ||
                      (param != nullptr && param->isBoolean());
  return {targetId, kind, param, block.index, block.right, presetDelta, source, number, toggle,
          -1, 0, 100, positional};
}

void MidiMapper::notifyChanged() {
  mapDirty.store(true);
  triggerAsyncUpdate();
}

void MidiMapper::handleAsyncUpdate() {
  // Keep the host's controller cache in sync after a user rearranges the
  // chain, undoes an edit or selects a preset. No gesture for these mirrors.
  for (const auto& side : powers)
    for (auto* power : side)
      if (power != nullptr) power->publishMirror();

  // 1. Commit a pending learn capture.
  const int number = capturedNumber.exchange(-1);
  if (number >= 0 && learnTargetId.isNotEmpty()) {
    const auto source = static_cast<Source>(capturedSource.load());
    if (isValidTarget(learnTargetId)) {
      replaceMapping(makeMapping(learnTargetId, source, number), true);
    }
    learnTargetId.clear();
    mapDirty.store(true);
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
  tree.setProperty("channel", channelFilter.load(), nullptr);
  if (advanced.load()) tree.setProperty("advanced", true, nullptr);

  const juce::SpinLock::ScopedLockType lock(mapLock);
  if (programLane != nullptr) {
    juce::ValueTree automation("HostAutomation");
    programLane->save(automation);
    for (auto* cc : ccLanes) cc->save(automation);
    if (automation.getNumProperties() != 0) tree.appendChild(automation, nullptr);
  }
  for (const auto& mapping : mappings) {
    // Older readers apply every recognised Mapping over the full travel.
    // Keep limited and reversed gain sweeps invisible to those readers.
    const bool ranged = mapping.start != 0 || mapping.end != 100;
    juce::ValueTree child(ranged ? "RangeMapping" : "Mapping");
    child.setProperty("targetId", mapping.targetId, nullptr);
    child.setProperty("source", sourceToString(mapping.source), nullptr);
    child.setProperty("number", mapping.number, nullptr);
    if (ranged) {
      child.setProperty("start", mapping.start, nullptr);
      child.setProperty("end", mapping.end, nullptr);
    }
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
      const bool ranged = child.hasType("RangeMapping");
      if (!ranged && !child.hasType("Mapping"))
        continue;
      const auto targetId = child.getProperty("targetId").toString();
      if (!isValidTarget(targetId))
        continue;  // unknown/renamed target in an old project: drop it
      const int number = static_cast<int>(child.getProperty("number", 0));
      if (number < 0 || number > 127) continue;
      auto mapping = makeMapping(targetId, sourceFromString(child.getProperty("source").toString()), number);
      if (ranged || child.hasProperty("start") || child.hasProperty("end")) {
        // Earlier sessions omitted either endpoint when it was the default.
        // Never widen a malformed range by clamping it to full travel.
        const auto start = ranged ? child["start"] : child.getProperty("start", 0);
        const auto end = ranged ? child["end"] : child.getProperty("end", 100);
        if (mapping.toggle || !mapping.param->isAutomatable() || !child["number"].isInt() ||
            child["source"].toString() != "cc" || !start.isInt() || !end.isInt())
          continue;
        mapping.start = static_cast<int>(start);
        mapping.end = static_cast<int>(end);
        if (mapping.start < 0 || mapping.start > 100 || mapping.end < 0 || mapping.end > 100 ||
            (ranged && mapping.start == 0 && mapping.end == 100))
          continue;
      }
      restored.push_back(std::move(mapping));
    }
  }

  // A learn request belongs to the project that armed it. A restore may
  // run off the message thread, so leave the inactive target string alone.
  learnArmed.store(false);
  capturedNumber.store(-1);
  channelFilter.store(channel);
  {
    const juce::SpinLock::ScopedLockType lock(mapLock);
    if (programLane != nullptr) {
      for (const auto& side : powers)
        for (auto* power : side) power->cancelNotification();
      const auto automation = tree.getChildWithName("HostAutomation");
      programLane->restore(automation);
      for (auto* cc : ccLanes) cc->restore(automation);
      pendingProgram.store(-1);
      pendingBlockToggles.store(0);
      pendingRightBlockToggles.store(0);
      pendingStereoToggles.store(0);
      pendingTunerToggles.store(0);
      pendingPresetSteps.store(0);
    }
    advanced.store(tree.hasType("MidiMappings") && static_cast<bool>(tree.getProperty("advanced", false)));
    mappings = std::move(restored);
  }
  notifyChanged();
}
