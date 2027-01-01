#include "HostedPlugin.h"
#include "Processor.h"
#include "PluginFormats.h"

#if JUCE_PLUGINHOST_LADSPA
#include JUCE_LADSPA_INCLUDE_PATH
#endif

namespace {
constexpr int kMaxState = 16 * 1024 * 1024;
constexpr int kMaxLv2Controls = 4096;
constexpr int kChunk = 4096;
constexpr double kRate = 48000;

// LV2 identifies input ports by symbol and numeric patch properties by URI.
// These are opaque lookup keys. Only a parameter declared by the locally
// approved effect can receive a restored value.
bool addLv2Control(std::map<juce::String, float>& controls, const juce::String& id, double value) {
  if (controls.size() >= kMaxLv2Controls || id.length() <= 4 || !std::isfinite(value) ||
      value < 0 || value > 1)
    return false;
  const auto key = id.substring(4);
  if (id.startsWith("sym:")) {
    if (id.length() > 256 || !key.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"))
      return false;
  } else if (!id.startsWith("des:") || id.length() > 1024 || key.indexOfChar(':') < 1 ||
             key.containsAnyOf(" \r\n\t")) {
    return false;
  }
  return controls.emplace(id, static_cast<float>(value)).second;
}

// Ignore a malformed supplement without losing the opaque plug-in state.
std::map<juce::String, float> readLv2Controls(const juce::ValueTree& tree) {
  std::map<juce::String, float> result;
  const auto controls = tree.getChildWithName("LV2Controls");
  if (controls.getNumChildren() > kMaxLv2Controls) return {};
  for (const auto& port : controls) {
    const auto id = port["id"];
    const auto value = port["value"];
    if (!port.hasType("Port") || !id.isString() || !value.isDouble() ||
        !addLv2Control(result, id.toString(), static_cast<double>(value)))
      return {};
  }
  return result;
}

#if JUCE_PLUGINHOST_VST3
#if JUCE_PLUGINHOST_LADSPA
// JUCE's scan first instantiates descriptor zero at 44.1 kHz. A failure
// there must not hide other effects in the same library.
struct LadspaFormat final : juce::LADSPAPluginFormat {
  void findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& types,
                           const juce::String& path) override {
    juce::DynamicLibrary library(path);
    const auto descriptor = reinterpret_cast<LADSPA_Descriptor_Function>(library.getFunction("ladspa_descriptor"));
    if (!descriptor) return;
    for (int index = 0;; ++index) {
      const auto* effect = descriptor(static_cast<unsigned long>(index));
      if (!effect) break;
      if (LADSPA_IS_INPLACE_BROKEN(effect->Properties)) continue;
      auto* type = types.add(std::make_unique<juce::PluginDescription>());
      type->fileOrIdentifier = path;
      type->pluginFormatName = getName();
      type->name = effect->Name ? effect->Name : "Unknown";
      type->uniqueId = type->deprecatedUid = index;
    }
  }
};
#endif

std::shared_ptr<juce::AudioPluginFormat> makeFormat(const juce::String& name) {
  if (name == "VST3") return std::make_shared<juce::VST3PluginFormat>();
  if (name == "LV2") {
    // Construction scans every LV2 bundle. Reuse the world on the message
    // thread until the last instance closes. JUCE loads selected bundles
    // individually too, so a newly installed effect can still be opened.
    static std::weak_ptr<juce::LV2PluginFormat> world;
    if (auto existing = world.lock()) return existing;
    auto host = std::make_shared<juce::LV2PluginFormat>();
    world = host;
    return host;
  }
#if JUCE_PLUGINHOST_AU
  if (name == "AU") return std::make_shared<juce::AudioUnitPluginFormat>();
#endif
#if JUCE_PLUGINHOST_LADSPA
  if (name == "LADSPA") return std::make_shared<LadspaFormat>();
#endif
  return {};
}

// JUCE's LADSPA reader consumes one normalised float per parameter and
// ignores the supplied byte count, even when the descriptor has changed.
bool validLadspaState(const juce::MemoryBlock& bytes, int count) {
  if (bytes.getSize() != static_cast<size_t>(count) * sizeof(float)) return false;
  const auto* data = static_cast<const char*>(bytes.getData());
  for (int i = 0; i < count; ++i) {
    const auto value = juce::readUnaligned<float>(data + i * sizeof(float));
    if (!std::isfinite(value) || value < 0 || value > 1) return false;
  }
  return true;
}

juce::String identity(const juce::PluginDescription& type) {
  // A file can export several classes. Match the class, never the list index.
  // Permissions are also separated by format. Preserve existing VST3 keys.
  return juce::String::toHexString(type.uniqueId) + "-" +
         juce::String::toHexString((type.manufacturerName + "/" + type.name).hashCode64());
}

juce::File permission(const juce::String& format, const juce::String& key) {
  jassert(plugin_formats::supported(format));
  return TONE3000Processor::getSettingsFile().getParentDirectory()
      .getChildFile("Approved" + format).getChildFile(key + ".xml");
}

// A nested dispatch inside vendor code can reach the same editor from two
// owners. The first one to claim it deletes it.
bool claimEditor(juce::Component* editor) {
  static const juce::Identifier retired{"t3kRetiredEditor"};
  if (editor == nullptr || editor->getProperties().contains(retired)) return false;
  editor->getProperties().set(retired, true);
  return true;
}

void retireEditor(juce::Component* editor) {
  if (claimEditor(editor)) delete editor;
}

juce::AudioProcessorEditor* makeEditor(juce::AudioPluginInstance& instance, const juce::String& format) {
  // Native LV2 views enqueue their writes for the next process block. While
  // stopped or bypassed a save would miss those changes. The host editor
  // writes through the same parameter cache that capture() reads.
  if (format == "LV2") return new juce::GenericAudioProcessorEditor(instance);
  auto* editor = instance.createEditorAndMakeActive();
  return editor != nullptr ? editor : new juce::GenericAudioProcessorEditor(instance);
}

struct PluginWindow final : juce::DocumentWindow {
  PluginWindow(juce::AudioProcessorEditor* editor, std::function<void()> closed)
      : DocumentWindow(editor->getAudioProcessor()->getName(), juce::Colours::black, closeButton),
        onClosed(std::move(closed)) {
    setUsingNativeTitleBar(true);
    setResizable(editor->isResizable(), false);
    setContentOwned(editor, true);
    centreWithSize(getWidth(), getHeight());
  }
  // This runs inside the window. Delete it afterwards, so the card that
  // opened it can show the editor inline again.
  void closeButtonPressed() override {
    setVisible(false);
    juce::MessageManager::callAsync([self = juce::Component::SafePointer<PluginWindow>(this)] {
      if (self != nullptr) self->onClosed();
    });
  }
  ~PluginWindow() override {
    claimEditor(getContentComponent());  // only this window ever owns it
    clearContentComponent();
  }
  std::function<void()> onClosed;
};
#endif
}  // namespace

struct HostedPlugin::Engine final : juce::AudioPlayHead, juce::AudioProcessorListener {
#if JUCE_PLUGINHOST_VST3
  // The LV2 instance may refer to metadata in its format's world.
  std::shared_ptr<juce::AudioPluginFormat> hostFormat;
#endif
  std::unique_ptr<juce::AudioPluginInstance> instance;
#if JUCE_PLUGINHOST_VST3
  std::unique_ptr<PluginWindow> window;
  // Owned by the UI component it sits in, or deleted here first.
  juce::Component::SafePointer<juce::AudioProcessorEditor> docked;
  // An editor is being created or deleted. Vendor code may pump messages.
  bool busy = false, closeRequested = false;

  // A vendor can dispatch Back, Close or a preset change while inside
  // createEditor, setScaleFactor or a native window notification. Do not
  // destroy its editor until the outermost call returns.
  struct EditorCall {
    explicit EditorCall(Engine& owner) : e(owner) { e.busy = true; }
    ~EditorCall() {
      if (e.closeRequested) {
        e.window.reset();
        retireEditor(e.docked.getComponent());
        e.closeRequested = false;
      }
      e.busy = false;
    }
    Engine& e;
  };
#endif
  juce::AudioBuffer<float> scratch{2, kChunk};
  juce::MidiBuffer midi;
  juce::int64 frame = 0;
  int channels = 2;
  std::atomic<int> latency{0};
  std::atomic<bool> needsFlush{false};
  bool processed = false;
  ChainOversampler dryIsland;
  juce::AudioBuffer<float> dryDelay;
  int cursor = 0, valid = 0, lastChannels = 0;

  void prepareBuffers() {
    midi.ensureSize(4096);
    instance->addListener(this);
    latency.store(instance->getLatencySamples());
    // Keep the existing headroom for changes to the effect's look-ahead.
    const int capacity = juce::jlimit(4096, 48000, instance->getLatencySamples());
    dryDelay.setSize(2, capacity * ChainOversampler::kMaxFactor);
  }

  // A patch property may still contain the default until its first update.
  // Never replay an untouched default over the vendor's state.
  std::unique_ptr<std::atomic<bool>[]> observed;
  int observedCount = 0;
  bool hasValue(int index) const noexcept {
    return index >= 0 && index < observedCount && observed[index].load(std::memory_order_relaxed);
  }
  void audioProcessorParameterChanged(juce::AudioProcessor*, int index, float) override {
    if (index >= 0 && index < observedCount) observed[index].store(true, std::memory_order_relaxed);
  }
  void audioProcessorChanged(juce::AudioProcessor* processor, const ChangeDetails& changes) override {
    if (changes.latencyChanged) latency.store(processor->getLatencySamples());
  }

  juce::Optional<PositionInfo> getPosition() const override {
    PositionInfo info;
    info.setTimeInSamples(frame);
    info.setTimeInSeconds(frame / kRate);
    // The standalone has no transport. Only the sample clock is known.
    return info;
  }

  ~Engine() override {
#if JUCE_PLUGINHOST_VST3
    window.reset();
    retireEditor(docked.getComponent());
#endif
    if (instance) {
      instance->removeListener(this);
      instance->releaseResources();
      instance->setPlayHead(nullptr);
    }
  }
};

HostedPlugin::HostedPlugin() = default;
HostedPlugin::~HostedPlugin() = default;
bool HostedPlugin::monoOnly() const noexcept { return engine && engine->channels == 1; }

#ifdef T3K_TEST_FILES_DIR
HostedPlugin::Ptr HostedPlugin::forTesting(std::unique_ptr<juce::AudioPluginInstance> instance) {
  Ptr plugin(new HostedPlugin());
  plugin->engine = std::make_unique<Engine>();
  plugin->engine->instance = std::move(instance);
  plugin->engine->prepareBuffers();
  return plugin;
}
#endif

juce::Array<juce::File> HostedPlugin::installed() {
  juce::Array<juce::File> files;
#if JUCE_PLUGINHOST_VST3
  // Enumerate file names only. In particular, do not instantiate Audio
  // Units or load LV2 bundle metadata just to populate the menu.
  const auto collect = [&](const juce::File& path, const juce::String& glob, int flags) {
    for (const auto& file : path.findChildFiles(flags, false, glob))
      if (plugin_formats::selectable(file)) files.addIfNotAlreadyThere(file);
  };
  juce::VST3PluginFormat vst;
  auto paths = vst.getDefaultLocationsToSearch();
#if JUCE_WINDOWS
  const auto local = juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA", {});
  if (juce::File::isAbsolutePath(local))
    paths.addIfNotAlreadyThere(juce::File(local).getChildFile("Programs/Common/VST3"));
#endif
  for (const auto& path : vst.searchPathsForPlugins(paths, true, false)) {
    const juce::File file(path);
    if (plugin_formats::selectable(file)) files.addIfNotAlreadyThere(file);
  }
  // Constructing JUCE's LV2 format also parses every installed bundle.
  // Leave that work until a player explicitly selects an LV2.
  auto extra = juce::SystemStats::getEnvironmentVariable("LV2_PATH", {});
#if JUCE_WINDOWS
  juce::FileSearchPath lv2(extra);
  for (auto location : {juce::File::userApplicationDataDirectory, juce::File::windowsProgramFilesCommon})
    lv2.addIfNotAlreadyThere(juce::File::getSpecialLocation(location).getChildFile("LV2"));
#else
  juce::FileSearchPath lv2(extra.replaceCharacter(':', ';'));
  lv2.addPath(juce::FileSearchPath("~/.lv2;/usr/local/lib/lv2;/usr/lib/lv2;/usr/local/lib64/lv2;/usr/lib64/lv2"));
#if JUCE_MAC
  lv2.addPath(juce::FileSearchPath("~/Library/Audio/Plug-Ins/LV2;/Library/Audio/Plug-Ins/LV2"));
#endif
#endif
  for (int i = 0; i < lv2.getNumPaths(); ++i)
    collect(lv2[i], "*.lv2", juce::File::findDirectories);
#if JUCE_PLUGINHOST_AU
  collect(juce::File("/Library/Audio/Plug-Ins/Components"), "*.component", juce::File::findDirectories);
  collect(juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Library/Audio/Plug-Ins/Components"),
          "*.component", juce::File::findDirectories);
#endif
#if JUCE_PLUGINHOST_LADSPA
  const auto ladspa = juce::LADSPAPluginFormat().getDefaultLocationsToSearch();
  for (int i = 0; i < ladspa.getNumPaths(); ++i)
    collect(ladspa[i], "*.so", juce::File::findFiles);
#endif
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
    return a.getFileName().compareNatural(b.getFileName()) < 0;
  });
#endif
  return files;
}

HostedPlugin::Ptr HostedPlugin::open(const juce::File& file, const HostedPlugin* saved, juce::String& error) {
  return create(file, saved, error, true);
}

HostedPlugin::Ptr HostedPlugin::create(const juce::File& file, const HostedPlugin* saved,
                                       juce::String& error, bool remember) {
#if JUCE_PLUGINHOST_VST3
  jassert(juce::MessageManager::getInstance()->isThisTheMessageThread());
  error = "Choose an installed audio effect in a supported format.";
  const auto kind = plugin_formats::label(file);
  if (!plugin_formats::selectable(file) || !file.exists()) return {};
  if (saved && saved->format != kind) {
    error = "Choose the original " + saved->format + " version of this effect.";
    return {};
  }
  try {
    auto host = makeFormat(kind);
    if (!host) return {};
    juce::OwnedArray<juce::PluginDescription> types;
    host->findAllTypesForFile(types, file.getFullPathName());
    for (const auto* type : types) {
      // Some bundles (including Bass Foundry) advertise zero channels in
      // moduleinfo.json. Negotiate the actual main buses after instantiation.
      if (type->isInstrument || type->name.equalsIgnoreCase("TONE3000")) continue;
      // JUCE needs the LADSPA descriptor index for instantiation. Read
      // the stable UniqueID, maker and label from the actual instance.
      if (saved && kind != "LADSPA" && identity(*type) != saved->key) {
        error = "Choose the same effect that was saved in this slot.";
        continue;
      }

      Ptr plugin(new HostedPlugin());
      auto& engine = *(plugin->engine = std::make_unique<Engine>());
      engine.instance = host->createInstanceFromDescription(*type, kRate, kChunk, error);
      if (!engine.instance) continue;
      auto& fx = *engine.instance;
      const auto description = kind == "LADSPA" ? fx.getPluginDescription() : *type;
      const auto key = identity(description);
      if (saved && key != saved->key) {
        error = "Choose the same effect that was saved in this slot.";
        continue;
      }
      if (fx.getBusCount(true) == 0 || fx.getBusCount(false) == 0) {
        error = "Choose an audio effect with a main input and output.";
        continue;
      }
      fx.setPlayHead(&engine);
      auto supports = [&](int count) {
        // A LADSPA effect has fixed ports. JUCE may accept a wider bus
        // here and silently reset it to the native width in prepareToPlay.
        if (kind == "LADSPA")
          return fx.getTotalNumInputChannels() == count && fx.getTotalNumOutputChannels() == count;
        const auto set = juce::AudioChannelSet::canonicalChannelSet(count);
        auto layout = fx.getBusesLayout();
        if (layout.inputBuses.isEmpty() || layout.outputBuses.isEmpty()) return false;
        for (auto* buses : {&layout.inputBuses, &layout.outputBuses}) {
          // LV2 ports without a speaker designation use discrete channels.
          // Keep the advertised layout when it already has the requested width.
          if (kind != "LV2" || (*buses)[0] != juce::AudioChannelSet::discreteChannels(count))
            buses->set(0, set);
          for (int i = 1; i < buses->size(); ++i) buses->set(i, juce::AudioChannelSet::disabled());
        }
        return fx.setBusesLayout(layout);
      };
      if (!supports(2)) {
        engine.channels = 1;
        if (!supports(1)) {
          error = "This plug-in needs a different channel layout.";
          continue;
        }
      }
      fx.setRateAndBufferSizeDetails(kRate, kChunk);
      if (saved) {
        plugin->settings = saved->settings;
        // Only the message thread replaces these bytes or opens an instance.
        if (auto* bytes = saved->settings->bytes.getBinaryData()) {
          if (kind == "LADSPA" && !validLadspaState(*bytes, fx.getParameters().size())) {
            error = "The saved LADSPA settings do not match this effect.";
            return {};
          }
          fx.setStateInformation(bytes->getData(), static_cast<int>(bytes->getSize()));
        }
      }
      fx.prepareToPlay(kRate, kChunk);
      // JUCE recreates LV2 instances during prepare, resetting its cache
      // from the saved ports. Replay pending edits after that reset.
      if (kind == "LV2") {
        engine.observedCount = fx.getParameters().size();
        engine.observed = std::make_unique<std::atomic<bool>[]>(static_cast<size_t>(engine.observedCount));
      }
      if (saved && kind == "LV2") {
        const auto& controls = saved->settings->lv2Controls;
        for (int i = 0; i < fx.getParameters().size(); ++i) {
          auto* parameter = fx.getHostedParameter(i);
          const auto it = controls.find(parameter->getParameterID());
          if (it != controls.end()) {
            parameter->setValue(it->second);
            engine.observed[i].store(true, std::memory_order_relaxed);
          }
        }
      }
      if (fx.getTotalNumInputChannels() != engine.channels || fx.getTotalNumOutputChannels() != engine.channels) {
        error = "This plug-in changed its channel layout.";
        continue;
      }
      engine.prepareBuffers();
      plugin->format = kind;
      plugin->name = type->name;
      plugin->key = key;
      const double tail = fx.getTailLengthSeconds();
      plugin->tail = std::isfinite(tail) ? juce::jlimit(0.0, 3600.0, tail) : 0;
      if (!plugin->capture()) {
        error = "Could not read the plug-in settings.";
        return {};
      }
      // Only a local selection grants permission. Never take a path from
      // an imported preset or a host session, even if it looks installed.
      if (remember) {
        const auto target = permission(kind, key);
        auto approval = description.createXml();
        // AU and LV2 use identifiers rather than paths in PluginDescription.
        // Store the selected bundle path in the local approval only.
        approval->setAttribute("localBundle", file.getFullPathName());
        if (!target.getParentDirectory().createDirectory() ||
            !target.replaceWithText(approval->toString())) {
          error = "Could not remember this plug-in on this computer.";
          return {};
        }
        plugin_formats::checkRecallMarkers(target, true);
      }
      engine.hostFormat = std::move(host);
      error.clear();
      return plugin;
    }
  } catch (...) {
    error = "The plug-in could not be opened.";
  }
#else
  juce::ignoreUnused(file, saved, remember);
  error = "Plug-in hosting needs the desktop standalone app.";
#endif
  return {};
}

HostedPlugin::Ptr HostedPlugin::read(const juce::ValueTree& tree) {
  Ptr slot(new HostedPlugin());
  // Preserve future formats offline. Only supported formats can reach
  // permission lookup or instantiation.
  const auto label = tree.getProperty("pluginFormat", "VST3");
  const auto kind = label.toString();
  if (!label.isString() || kind.isEmpty() || kind.length() > 32 ||
      !kind.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
    return slot;
  slot->format = kind;
  slot->name = tree.getProperty("pluginName", kind).toString().substring(0, 128);
  const auto id = tree["pluginKey"].toString();
  const auto data = tree["pluginState"];
  if (id.isNotEmpty() && id.length() <= 32 && id.containsOnly("0123456789abcdef-") &&
      (data.isVoid() || (data.isBinaryData() && data.getBinaryData()->getSize() <= kMaxState))) {
    slot->key = id;
    if (auto* shared = dynamic_cast<Settings*>(tree["pluginHistory"].getObject())) {
      slot->settings = shared;
    } else {
      slot->settings->bytes = data;
      if (kind == "LV2") slot->settings->lv2Controls = readLv2Controls(tree);
    }
  }
  return slot;
}

HostedPlugin::Ptr HostedPlugin::recall() const {
#if JUCE_PLUGINHOST_VST3
  if (key.isEmpty() || !plugin_formats::supported(format)) return {};
  juce::PluginDescription type;
  const auto approval = permission(format, key);
  const auto xml = juce::XmlDocument::parse(approval);
  if (!xml || !type.loadFromXml(*xml) || identity(type) != key) return {};
  const auto path = xml->getStringAttribute("localBundle", type.fileOrIdentifier);
  if (!juce::File::isAbsolutePath(path)) return {};
  juce::String error;
  return plugin_formats::tryRecall(approval, [&] { return create(juce::File(path), this, error, false); });
#endif
  return {};
}

bool HostedPlugin::matchesHistory(const juce::ValueTree& tree) const {
  return tree["pluginHistory"].getObject() == settings.get();
}

void HostedPlugin::write(juce::ValueTree& tree, bool history) const {
  if (format != "VST3") tree.setProperty("pluginFormat", format, nullptr);
  tree.setProperty("pluginKey", key, nullptr);
  tree.setProperty("pluginName", name, nullptr);
  if (const auto previous = tree.getChildWithName("LV2Controls"); previous.isValid())
    tree.removeChild(previous, nullptr);
  if (history) {
    tree.setProperty("pluginHistory", juce::var(settings.get()), nullptr);
    return;
  }
  const juce::ScopedLock lock(settings->lock);
  if (settings->bytes.isBinaryData()) tree.setProperty("pluginState", settings->bytes, nullptr);
  if (format == "LV2" && !settings->lv2Controls.empty()) {
    juce::ValueTree controls("LV2Controls");
    for (const auto& [id, value] : settings->lv2Controls)
      controls.appendChild(juce::ValueTree("Port", {{"id", id}, {"value", value}}), nullptr);
    tree.appendChild(controls, nullptr);
  }
}

bool HostedPlugin::capture() {
  if (!engine) return true;
  try {
    juce::MemoryBlock bytes;
    engine->instance->getStateInformation(bytes);
    if (bytes.getSize() > kMaxState) return false;
    // LV2 getStateInformation reads the ports last consumed by processBlock.
    // The host can edit the parameter cache while audio is stopped or bypassed.
    std::map<juce::String, float> controls;
    if (format == "LV2") {
      auto& fx = *engine->instance;
      for (int i = 0; i < fx.getParameters().size(); ++i) {
        const auto* parameter = fx.getHostedParameter(i);
        const auto id = parameter->getParameterID();
        const bool include = id.startsWith("sym:") || (id.startsWith("des:") && engine->hasValue(i));
        if (include && !addLv2Control(controls, id, parameter->getValue())) return false;
      }
    }
    juce::var captured(bytes);
    const juce::ScopedLock lock(settings->lock);
    settings->bytes = std::move(captured);
    settings->lv2Controls = std::move(controls);
    return true;
  } catch (...) {
    return false;
  }
}

bool HostedPlugin::showEditor() {
#if JUCE_PLUGINHOST_VST3
  if (!engine || engine->busy) return false;
  const auto keep = shared_from_this();
  auto& e = *engine;
  Engine::EditorCall call(e);
  if (!e.window) {
    // One editor per instance: take it out of the card first.
    retireEditor(e.docked.getComponent());
    auto* editor = makeEditor(*e.instance, format);
    e.window = std::make_unique<PluginWindow>(editor, [weak = weak_from_this()] {
      if (const auto self = weak.lock()) self->closeEditor();
    });
  }
  e.window->setVisible(true);
  if (!e.closeRequested) e.window->toFront(true);
  return !e.closeRequested;
#else
  return false;
#endif
}

juce::AudioProcessorEditor* HostedPlugin::dockEditor(juce::Component& host) {
#if JUCE_PLUGINHOST_VST3
  if (!engine || engine->busy || engine->window) return nullptr;
  const auto keep = shared_from_this();
  auto& e = *engine;
  if (e.docked != nullptr && e.docked->getParentComponent() == &host) return e.docked.getComponent();
  Engine::EditorCall call(e);
  const juce::Component::SafePointer<juce::Component> target(&host);
  retireEditor(e.docked.getComponent());  // still in a card that is going away
#if JUCE_WINDOWS
  auto* editor = makeEditor(*e.instance, format);
#else
  // Native X11 and Cocoa peers can obscure the surrounding JUCE overlays.
  // Show the same instance's parameters here and its own UI in the window.
  auto* editor = new juce::GenericAudioProcessorEditor(*e.instance);
  editor->setSize(host.getWidth(), host.getHeight());
#endif
  if (target == nullptr) {
    // The card closed while the vendor built its editor.
    retireEditor(editor);
    return nullptr;
  }
  e.docked = editor;
  // JUCE attaches the vendor view when the editor becomes visible, so show
  // it only once it is in the host.
  editor->setVisible(false);
  target->addAndMakeVisible(editor);
  return e.closeRequested ? nullptr : e.docked.getComponent();
#else
  juce::ignoreUnused(host);
  return nullptr;
#endif
}

bool HostedPlugin::setDockScale(const juce::Component& host, float scale) {
#if JUCE_PLUGINHOST_VST3
  if (!engine || engine->busy || !engine->docked || engine->docked->getParentComponent() != &host) return false;
  const auto keep = shared_from_this();
  Engine::EditorCall call(*engine);
  engine->docked->setScaleFactor(scale);
  return true;
#else
  juce::ignoreUnused(host, scale);
  return false;
#endif
}

void HostedPlugin::undockEditor(const juce::Component& host) {
#if JUCE_PLUGINHOST_VST3
  if (!engine || engine->docked == nullptr || engine->docked->getParentComponent() != &host) return;
  const auto keep = shared_from_this();
  if (engine->busy) {
    engine->closeRequested = true;
    return;
  }
  Engine::EditorCall call(*engine);
  retireEditor(engine->docked.getComponent());
#else
  juce::ignoreUnused(host);
#endif
}

bool HostedPlugin::editorInWindow() const {
#if JUCE_PLUGINHOST_VST3
  return engine && engine->window;
#else
  return false;
#endif
}

void HostedPlugin::closeEditor() {
#if JUCE_PLUGINHOST_VST3
  if (!engine) return;
  const auto keep = shared_from_this();
  if (engine->busy) {
    engine->closeRequested = true;
    return;
  }
  Engine::EditorCall call(*engine);
  // Move out first: a nested dispatch then sees no window to show again.
  if (auto window = std::move(engine->window)) window.reset();
  retireEditor(engine->docked.getComponent());
#endif
}

void HostedPlugin::prepareDry(int factor, int maxBaseFrames) {
  if (!engine) return;
  engine->dryIsland.prepare(factor, factor > 1 ? maxBaseFrames : 1);
  // Once the effect returns, its scratch can hold the undelayed input for a bypass fade.
  engine->scratch.setSize(2, std::max(kChunk, maxBaseFrames * factor), false, false, true);
  engine->valid = 0;
}

void HostedPlugin::reset() noexcept {
  if (!engine) return;
  engine->frame = 0;
  engine->cursor = engine->valid = 0;
  engine->dryIsland.reset();
}

bool HostedPlugin::park() noexcept {
  if (!engine || !engine->processed) return false;
  reset();
  engine->processed = false;
  return !engine->needsFlush.exchange(true);
}

void HostedPlugin::flush() {
  if (!engine || !engine->needsFlush.load()) return;
  auto& fx = *engine->instance;
  const juce::ScopedLock lock(fx.getCallbackLock());
  if (!engine->needsFlush.exchange(false)) return;
  fx.reset();
}

void HostedPlugin::alignDry(juce::AudioBuffer<float>& dry, int channels, int frames,
                            juce::LinearSmoothedValue<float> fade) noexcept {
  auto& e = *engine;
  const int capacity = e.dryDelay.getNumSamples();
  const int lag = e.latency.load();
  const bool delayed = lag > 0 && lag <= capacity;
  if (!delayed || e.lastChannels != channels)
    e.valid = 0;
  e.lastChannels = channels;
  if (!delayed && !e.dryIsland.isActive()) return;

  const bool fading = fade.isSmoothing() || fade.getCurrentValue() < 1.0f;
  if (fading)
    for (int ch = 0; ch < channels; ++ch)
      e.scratch.copyFrom(ch, 0, dry, ch, 0, frames);

  // Match the wet filters' phase even for a zero-latency effect. Delay
  // between the filters, where one sample is one vendor sample.
  e.dryIsland.processBaseRateIsland(dry.getArrayOfWritePointers(), channels, frames,
                                    [&](float* const* audio, int count) {
    if (!delayed) return;
    for (int i = 0; i < count; ++i) {
      const int read = e.cursor < lag ? e.cursor + capacity - lag : e.cursor - lag;
      for (int ch = 0; ch < channels; ++ch) {
        auto* line = e.dryDelay.getWritePointer(ch);
        const float sample = e.valid >= lag ? line[read] : 0;
        line[e.cursor] = audio[ch][i];
        audio[ch][i] = sample;
      }
      if (++e.cursor == capacity) e.cursor = 0;
      if (e.valid < capacity) ++e.valid;
    }
  });

  if (fading) {
    for (int i = 0; i < frames; ++i) {
      const float amount = fade.getNextValue();
      for (int ch = 0; ch < channels; ++ch) {
        auto& sample = dry.getWritePointer(ch)[i];
        sample = amount * sample + (1.0f - amount) * e.scratch.getReadPointer(ch)[i];
      }
    }
  }
}

HostedPlugin::Result HostedPlugin::process(float* const* audio, int channels, int frames) noexcept {
  if (!engine) return Result::failed;
  auto& e = *engine;
  auto& fx = *e.instance;
  const juce::ScopedTryLock lock(fx.getCallbackLock());
  if (!lock.isLocked() || e.needsFlush.load() || fx.isSuspended()) return Result::unavailable;
  if (fx.getTotalNumInputChannels() != e.channels || fx.getTotalNumOutputChannels() != e.channels)
    return Result::failed;
  try {
    for (int offset = 0; offset < frames; offset += kChunk) {
      const auto n = std::min(frames - offset, kChunk);
      juce::AudioBuffer<float> block(e.scratch.getArrayOfWritePointers(), e.channels, n);
      for (int ch = 0; ch < e.channels; ++ch)
        block.copyFrom(ch, 0, audio[ch % channels] + offset, n);
      if (channels == 2 && e.channels == 1) {
        block.addFrom(0, 0, audio[1] + offset, n);
        block.applyGain(0.5f);
      }
      e.midi.clear();
      fx.processBlock(block, e.midi);
      e.processed = true;
      e.frame += n;
      if (channels == 1 && e.channels == 2) {
        block.addFrom(0, 0, block, 1, 0, n);
        block.applyGain(0, 0, n, 0.5f);
      }
      for (int ch = 0; ch < channels; ++ch) {
        const auto* samples = block.getReadPointer(ch % e.channels);
        for (int i = 0; i < n; ++i)
          if (!std::isfinite(samples[i])) return Result::failed;
        juce::FloatVectorOperations::copy(audio[ch] + offset, samples, n);
      }
    }
    return Result::processed;
  } catch (...) {
    return Result::failed;
  }
}
