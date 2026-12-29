#include "PresetManager.h"
#include "PresetSetlists.h"
#include "StoreLock.h"

#include <algorithm>
#include <set>
#include <juce_cryptography/juce_cryptography.h>

namespace {
constexpr int kMaxPresets = 4096;
constexpr int kMaxIndexBytes = 1024 * 1024;
constexpr juce::int64 kMaxInMemoryPresetBytes = 1024 * 1024;
// Leave room for deflate overhead and two headers per entry near the
// physical ZIP limit. The limit on the actual archive still applies.
constexpr juce::int64 kIndexHeadroom = 16LL * 1024 * 1024;
constexpr juce::int64 kMaxPresetBytes = 256LL * 1024 * 1024;
constexpr juce::int64 kMaxBackupBytes = 2LL * 1024 * 1024 * 1024;
constexpr const char* kManifest = "backup.json";

struct ScratchDirectory {
  juce::File dir;
  explicit ScratchDirectory(const juce::File& parent)
      : dir(parent.getChildFile("t3k-backup-" + juce::Uuid().toString())) {}
  ~ScratchDirectory() { dir.deleteRecursively(); }
};

bool validPreset(const juce::ValueTree& tree) {
  return tree.hasType(PresetManager::kPresetTag) &&
         static_cast<int>(tree.getProperty("schemaVersion", 1)) == 1 &&
         tree.getChildWithName("ChainSnapshot").isValid() &&
         tree.getChildWithName("Params").isValid();
}

juce::Result fail(const juce::String& message) { return juce::Result::fail(message); }

bool cancelled() {
  const auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob();
  return job != nullptr && job->shouldExit();
}

// ZipFile::Builder holds every source until destruction. Open each one
// lazily and close it at EOF, checking for teardown on each 4 KiB read.
class BackupInput final : public juce::InputStream {
public:
  explicit BackupInput(const juce::File& file) : source(file), size(file.getSize()) {}
  juce::int64 getTotalLength() override { return size; }
  juce::int64 getPosition() override { return position; }
  bool setPosition(juce::int64 p) override { return p == position; }
  bool isExhausted() override { return position >= size; }
  int read(void* data, int bytes) override {
    if (cancelled()) return -1;
    if (!input) input = source.createInputStream();
    const int count = input ? input->read(data, bytes) : -1;
    if (count <= 0) return -1;
    position += count;
    if (isExhausted()) input.reset();
    return count;
  }
private:
  const juce::File source;
  const juce::int64 size;
  juce::int64 position = 0;
  std::unique_ptr<juce::FileInputStream> input;
};

struct PluginNotes {
  std::set<juce::String> names, otherFormats;
  juce::StringArray warnings;
};

// Inspect the saved tree directly. A transfer never needs a plug-in host or
// permission to instantiate anything. The full state stays in each slot.
void inspectPreset(const juce::ValueTree& tree, const juce::String& name,
                   PluginNotes& plugins, juce::StringArray& warnings) {
  bool missingModel = false;
  for (const auto& lane : tree.getChildWithName("ChainSnapshot")) {
    if (!lane.getType().toString().endsWith("ChainBlocks")) continue;
    for (const auto& block : lane) {
      const bool insert = block["type"].toString() == "insert";
      const auto effect = block["effectType"].toString();
      if (insert && (effect == "vst3" || effect == "plugin")) {
        const auto format = effect == "vst3" ? juce::String("VST3") : block["pluginFormat"].toString();
        if (format != "VST3" && format != "AU" && format != "LV2" && format != "LADSPA") continue;
        const auto label = block["pluginName"].toString().trim();
        // One extra entry distinguishes a full list from an incomplete one.
        auto& checklist = format == "VST3" ? plugins.names : plugins.otherFormats;
        if (checklist.size() <= kMaxPresets && label.isNotEmpty() &&
            !juce::File::isAbsolutePath(label) && !label.containsAnyOf("\\\r\n"))
          checklist.insert(format == "VST3" ? label.substring(0, 128) : format + " / " + label.substring(0, 128));
        continue;
      }
      // Built-in effects also use insert slots. They have no model file.
      if (insert || missingModel) continue;
      const auto active = block.getProperty("activeModelId");
      bool found = false;
      for (const auto& model : block.getChildWithName("ModelCache")) {
        if (active.isVoid() || model.getProperty("modelId") != active) continue;
        const auto* bytes = model.getProperty("data").getBinaryData();
        if (bytes != nullptr && bytes->getSize() > 0) { found = true; break; }
      }
      if (!found) missingModel = true;
    }
  }
  if (missingModel) warnings.add("Missing model in " + name.substring(0, 128));
  if (static_cast<bool>(tree["pluginStateIncomplete"]))
    plugins.warnings.add("Check plug-in settings in " + name.substring(0, 128));
}

struct Index {
  juce::StringArray presets, hashes;
  juce::var sets;
};

juce::Result readBackupIndex(juce::ZipFile& zip, Index& index) {
  auto& presets = index.presets;
  if (zip.getNumEntries() < 1 || zip.getNumEntries() > kMaxPresets + 1)
    return fail("This is not a TONE3000 preset or preset backup.");
  std::set<juce::String> names;
  juce::int64 total = 0;
  for (int i = 0; i < zip.getNumEntries(); ++i) {
    const auto* entry = zip.getEntry(i);
    const auto& name = entry->filename;
    // No paths or symlinks are ever extracted. Only our flat file format.
    if (entry->isSymbolicLink || name.isEmpty() || name.containsAnyOf("/\\:") ||
        name == "." || name == ".." || !names.insert(name).second ||
        (name != kManifest && !name.endsWith(PresetManager::kFileExtension)) || entry->uncompressedSize <= 0 ||
        entry->uncompressedSize > (name == kManifest ? kMaxIndexBytes : kMaxPresetBytes) ||
        (total += entry->uncompressedSize) > kMaxBackupBytes)
      return fail("The backup contains invalid or oversized files.");
  }
  const auto manifestIndex = zip.getIndexOfFileName(kManifest);
  if (manifestIndex < 0) return fail("The backup index is missing.");
  std::unique_ptr<juce::InputStream> manifestStream(zip.createStreamForEntry(manifestIndex));
  if (!manifestStream) return fail("Could not read the backup index.");
  juce::MemoryOutputStream manifestBytes;
  const auto expectedManifestBytes = zip.getEntry(manifestIndex)->uncompressedSize;
  if (manifestBytes.writeFromInputStream(*manifestStream, expectedManifestBytes + 1) != expectedManifestBytes)
    return fail("The backup index is truncated or corrupt.");
  const auto manifest = juce::JSON::parse(manifestBytes.toUTF8());
  const auto presetFiles = manifest.getProperty("presets", {});
  const auto* files = presetFiles.getArray();
  const int version = manifest["version"];
  if (manifest.getProperty("format", "").toString() != "TONE3000 user preset backup" ||
      !manifest["version"].isInt() || (version != 1 && version != 2) || files == nullptr ||
      (version == 1 && files->isEmpty()) || files->size() != zip.getNumEntries() - 1)
    return fail("The backup index is invalid or uses an unsupported version.");
  if (version == 2) {
    index.sets = manifest["setlists"];
    if (!index.sets.isArray() || index.sets.size() == 0) return fail("Missing setlists in the backup.");
  } else if (manifest.hasProperty("setlists")) {
    return fail("Unsupported setlist format.");
  }
  // Existing v1 archives predate per-preset checksums.
  if (version == 2 || manifest.hasProperty("sha256")) {
    const auto* hashes = manifest["sha256"].getArray();
    if (!hashes || hashes->size() != files->size()) return fail("Missing preset checksums.");
    for (const auto& hash : *hashes) {
      if (!hash.isString() || hash.toString().length() != 64) return fail("Invalid preset checksum.");
      index.hashes.add(hash.toString());
    }
  }
  for (const auto& item : *files) {
    const auto filename = item.toString();
    if (!item.isString() || filename == kManifest || zip.getIndexOfFileName(filename) < 0 ||
        presets.contains(filename))
      return fail("The backup index refers to missing or repeated presets.");
    presets.add(filename);
  }
  return juce::Result::ok();
}
}

juce::Result PresetManager::exportBackup(const juce::File& archive, const juce::String& setlists,
                                         juce::String* warning) const {
  juce::StringArray warnings;
  std::vector<t3k::setlists::List> lists;
  const bool skippedLists = setlists.isNotEmpty() &&
                            t3k::setlists::read(juce::JSON::parse(setlists), lists).failed();
  if (skippedLists) {
    lists.clear();
    warnings.add("Presets only. Could not read setlists.");
  }
  std::set<juce::String> referenced;
  for (const auto& list : lists)
    for (const auto& slot : list.slots) referenced.insert(slot.id);
  ScratchDirectory scratch(juce::File::getSpecialLocation(juce::File::tempDirectory));
  if (scratch.dir.createDirectory().failed()) return fail("Could not create the backup folder.");
  juce::ZipFile::Builder zip;
  juce::Array<juce::var> files, hashes;
  std::map<juce::String, int> positions;
  PluginNotes plugins;
  juce::int64 total = 0;
  {
    // Protect the id-to-file mapping until every selected preset has a
    // private copy. Release before hashing, compression and verification.
    const t3k::StoreLock lock(userDir);
    if (!lock) return fail("The preset library is busy. Try exporting again.");
    const auto all = entries();
    const auto count = std::count_if(all.begin(), all.end(), [](const Entry& e) { return !e.info.factory; });
    if (count == 0 && lists.empty()) return fail("No presets to export. Save one first.");
    if (count > kMaxPresets) return fail("Too many presets for one backup.");
    // A damaged file must not silently disappear from a backup.
    if (userDir.findChildFiles(juce::File::findFiles, false, "*.t3kpreset").size() != count)
      return fail("A user preset could not be read. The backup was not created.");
    for (const auto& entry : all) {
      if (cancelled()) return fail("Export cancelled.");
      if (entry.info.factory && !referenced.contains(entry.info.id)) continue;
      if (files.size() >= kMaxPresets || entry.file.getSize() > kMaxPresetBytes)
        return fail("The presets are too large for one backup.");
      auto tree = t3k::presetfile::read(entry.file);
      if (!validPreset(tree)) return fail("Could not read preset: " + entry.info.name);
      inspectPreset(tree, entry.info.name, plugins, warnings);
      // Pin legacy/duplicate-file ids before changing filenames inside the ZIP.
      tree.setProperty("id", entry.info.id.fromFirstOccurrenceOf(":", false, false), nullptr);
      tree.setProperty("name", entry.info.name, nullptr);
      const auto filename = juce::String(files.size() + 1).paddedLeft('0', 4) + " " +
                            t3k::presetfile::sanitizeStem(entry.info.name) + kFileExtension;
      const auto file = scratch.dir.getChildFile(filename);
      if (!t3k::presetfile::write(file, tree)) return fail("Could not prepare preset: " + entry.info.name);
      if (file.getSize() > kMaxPresetBytes || (total += file.getSize()) > kMaxBackupBytes)
        return fail("The presets are too large for one backup.");
      positions.emplace(entry.info.id, files.size());
      files.add(filename);
    }
  }
  for (const auto& name : files) {
    if (cancelled()) return fail("Export cancelled.");
    const auto file = scratch.dir.getChildFile(name.toString());
    hashes.add(juce::SHA256(file).toHexString());
    zip.addEntry(std::make_unique<BackupInput>(file), 6, name.toString(), file.getLastModificationTime());
  }
  juce::DynamicObject::Ptr manifest = new juce::DynamicObject();
  manifest->setProperty("format", "TONE3000 user preset backup");
  manifest->setProperty("version", lists.empty() ? 1 : 2);
  manifest->setProperty("sha256", hashes);
  if (!lists.empty()) manifest->setProperty("setlists", t3k::setlists::encode(lists, positions, warnings));
  manifest->setProperty("presets", files); // array order is the user/MIDI order
  if (warning) {
    *warning = warnings.isEmpty() ? juce::String() : "Exported. " + warnings[0];
    // The editor shows a single line. Keep long names in the index.
    if (!plugins.warnings.isEmpty()) {
      if (skippedLists)
        *warning = "Presets only. Check setlists and plug-in settings.";
      else if (!warnings.isEmpty())
        *warning = "Check backup.json and plug-in settings.";
      else if (plugins.warnings.size() == 1 && plugins.warnings[0].length() <= 48)
        *warning = "Exported. " + plugins.warnings[0];
      else
        *warning = "Exported with warnings. Check plug-in settings.";
    } else {
      if (warnings.size() > 1) {
        if (!warning->endsWithChar('.')) *warning += ".";
        *warning += " See backup.json.";
      }
      if (warning->length() > 60)
        *warning = skippedLists ? "Presets only. Check backup.json for warnings."
                                : "Exported with warnings. Check backup.json.";
    }
  }

  // Optional notes must never displace a preset, a setlist or an existing
  // warning. If they do not fit, write the original index without them.
  if (!warnings.isEmpty()) manifest->setProperty("warnings", warnings);
  if (kMaxBackupBytes - total >= kIndexHeadroom) {
    const auto addList = [&](const juce::Identifier& property, const auto& entries) {
      if (entries.empty() || entries.size() > kMaxPresets) return;
      juce::Array<juce::var> names;
      for (const auto& name : entries) names.add(name);
      manifest->setProperty(property, names);
    };
    addList("requiredVst3", plugins.names);
    addList("otherPlugins", plugins.otherFormats);
    if (!plugins.warnings.isEmpty()) {
      plugins.warnings.addArray(warnings);
      manifest->setProperty("warnings", plugins.warnings);
    }
  }
  auto json = juce::JSON::toString(juce::var(manifest.get()));
  if (json.getNumBytesAsUTF8() > kMaxIndexBytes) {
    manifest->removeProperty("requiredVst3");
    manifest->removeProperty("otherPlugins");
    if (warnings.isEmpty()) manifest->removeProperty("warnings");
    else manifest->setProperty("warnings", warnings);
    json = juce::JSON::toString(juce::var(manifest.get()));
  }
  if (json.getNumBytesAsUTF8() > kMaxIndexBytes ||
      total + static_cast<juce::int64>(json.getNumBytesAsUTF8()) > kMaxBackupBytes)
    return fail("The backup index or presets are too large.");
  const auto manifestFile = scratch.dir.getChildFile(kManifest);
  if (!manifestFile.replaceWithData(json.toRawUTF8(), json.getNumBytesAsUTF8()))
    return fail("Could not write the backup index.");
  zip.addFile(manifestFile, 6, kManifest);
  juce::TemporaryFile output(archive);
  if (cancelled()) return fail("Export cancelled.");
  {
    juce::FileOutputStream stream(output.getFile());
    if (!stream.openedOk() || !zip.writeToStream(stream, nullptr)) return fail("Could not write the backup ZIP.");
    stream.flush();
    if (stream.getStatus().failed()) return fail("Could not finish writing the backup ZIP.");
  }
  // Verify the closed ZIP before replacing the player's previous backup.
  {
    juce::ZipFile check(output.getFile());
    if (output.getFile().getSize() > kMaxBackupBytes || check.getNumEntries() != files.size() + 1)
      return fail("Could not verify the backup ZIP.");
    for (int i = 0; i < check.getNumEntries(); ++i) {
      if (cancelled()) return fail("Export cancelled.");
      const auto expected = i == files.size() ? juce::SHA256(manifestFile).toHexString() : hashes[i].toString();
      std::unique_ptr<juce::InputStream> input(check.createStreamForEntry(i));
      if (!input || juce::SHA256(*input).toHexString() != expected)
        return fail("Could not verify the backup ZIP.");
    }
  }
  return output.overwriteTargetFileWithTemporary() ? juce::Result::ok() : fail("Could not save the backup ZIP.");
}

juce::Result PresetManager::importPresets(const juce::Array<juce::File>& files, const Setlists& sets) const {
  std::vector<t3k::setlists::List> incoming;
  std::map<juce::String, juce::String> importedNames;
  // Stage on the store's volume so commits are renames. Nothing is added
  // until every preset has been read and validated.
  if (userDir.createDirectory().failed()) return fail("Could not open the presets folder.");
  ScratchDirectory scratch(userDir);
  if (scratch.dir.createDirectory().failed()) return fail("Could not create the import folder.");
  std::set<juce::String> usedNames;
  juce::StringArray order;
  const auto originalLibrary = entries();
  for (const auto& entry : originalLibrary) {
    order.add(entry.info.id);
    if (!entry.info.factory) usedNames.insert(entry.info.name.toLowerCase());
  }
  std::vector<juce::File> staged;
  // Every import is a copy: a new id, and "Lead (2)" when the name is taken.
  auto stage = [&](juce::ValueTree tree) {
    const auto original = tree.getProperty("name", "Preset").toString().trim();
    const auto baseName = original.isEmpty() ? juce::String("Preset") : original;
    auto name = baseName;
    for (int n = 2; usedNames.count(name.toLowerCase()) != 0; ++n)
      name = baseName + " (" + juce::String(n) + ")";
    usedNames.insert(name.toLowerCase());
    const auto id = juce::Uuid().toString();
    tree.setProperty("id", id, nullptr);
    tree.setProperty("name", name, nullptr);
    const auto target = t3k::presetfile::uniqueFile(scratch.dir, t3k::presetfile::sanitizeStem(name));
    if (!t3k::presetfile::write(target, tree)) return false;
    staged.push_back(target);
    order.add("user:" + id);
    importedNames.emplace("user:" + id, name);
    return true;
  };

  for (const auto& file : files) {
    if (cancelled()) return fail("Import cancelled.");
    // A preset file opens with its own magic; anything else has to be a backup.
    if (t3k::presetfile::readHeader(file).valid) {
      if (file.getSize() > kMaxPresetBytes) return fail("The preset is too large.");
      const auto tree = t3k::presetfile::read(file);
      if (!validPreset(tree)) return fail("The preset is invalid.");
      if (!stage(tree)) return fail("Could not stage the imported presets.");
      continue;
    }
    juce::ZipFile zip(file);
    Index index;
    if (const auto result = readBackupIndex(zip, index); result.failed()) return result;
    juce::StringArray ids;
    for (const auto& filename : index.presets) {
      if (cancelled()) return fail("Import cancelled.");
      const int entry = zip.getIndexOfFileName(filename);
      std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(entry));
      if (!input) return fail("Could not read a preset from the ZIP.");
      const auto size = zip.getEntry(entry)->uncompressedSize;
      const auto expected = index.hashes.isEmpty() ? juce::String() : index.hashes[ids.size()];
      juce::ValueTree tree;
      if (size <= kMaxInMemoryPresetBytes) {
        const auto length = static_cast<size_t>(size);
        juce::MemoryBlock bytes(length + 1);
        juce::MemoryOutputStream stream(bytes.getData(), bytes.getSize());
        // MemoryOutputStream caps the copy at the reported length, hiding the extra byte.
        if (stream.OutputStream::writeFromInputStream(*input, size + 1) != size)
          return fail("A preset in the backup is truncated or corrupt.");
        if (expected.isNotEmpty() && juce::SHA256(bytes.getData(), length).toHexString() != expected)
          return fail("A preset failed its checksum. Try another backup.");
        juce::MemoryInputStream source(bytes.getData(), length, false);
        tree = t3k::presetfile::read(source);
      } else {
        const auto source = scratch.dir.getChildFile("source.tmp");
        {
          juce::FileOutputStream stream(source);
          if (!stream.openedOk() || stream.writeFromInputStream(*input, size + 1) != size)
            return fail("A preset in the backup is truncated or corrupt.");
          stream.flush();
          if (stream.getStatus().failed()) return fail("Could not unpack the backup.");
        }
        if (expected.isNotEmpty() && juce::SHA256(source).toHexString() != expected)
          return fail("A preset failed its checksum. Try another backup.");
        tree = t3k::presetfile::read(source);
        source.deleteFile();
      }
      if (!validPreset(tree)) return fail("The backup contains an invalid preset.");
      if (!stage(tree)) return fail("Could not stage the imported presets.");
      ids.add(order[order.size() - 1]);
    }
    if (index.sets.isArray())
      if (auto result = t3k::setlists::read(index.sets, incoming, &ids); result.failed()) return result;
  }

  juce::String next;
  const auto previousOrder = scratch.dir.getChildFile("previous.json");
  if (!incoming.empty()) {
    if (!sets.replace) return fail("Could not read setlists. Try importing again.");
    auto current = juce::JSON::parse(sets.snapshot.isEmpty() ? "[]" : sets.snapshot);
    if (auto result = t3k::setlists::append(current, incoming, importedNames); result.failed()) return result;
    next = juce::JSON::toString(current, true);
  }

  // Keep validation and decompression outside the commit window. A second
  // editor might have reordered or renamed presets while we staged files.
  if (cancelled()) return fail("Import cancelled.");
  if (staged.empty()) {
    if (incoming.empty()) return fail("Nothing to import.");
    return sets.replace(next) ? juce::Result::ok() : fail("Setlists changed or could not be saved. Try importing again.");
  }
  const t3k::StoreLock lock(userDir);
  if (!lock) return fail("The preset library is busy. Try importing again.");
  const auto currentLibrary = entries();
  if (!std::equal(currentLibrary.begin(), currentLibrary.end(), originalLibrary.begin(), originalLibrary.end(),
                  [](const Entry& a, const Entry& b) { return a.info.id == b.info.id && a.info.name == b.info.name; }))
    return fail("The preset library changed. Try importing again.");
  if (!incoming.empty() && orderFile().exists() && !orderFile().copyFileTo(previousOrder))
    return fail("Could not preserve the current preset order.");

  std::vector<juce::File> added;
  auto undo = [&](const juce::String& message) {
    bool removed = true;
    for (const auto& preset : added)
      if (!preset.deleteFile()) removed = false;
    if (!removed) return fail("Incomplete rollback. Check the preset folder and order before retrying.");
    return fail(message);
  };
  for (const auto& preset : staged) {
    const auto target = t3k::presetfile::uniqueFile(userDir, preset.getFileNameWithoutExtension());
    if (!preset.moveFileTo(target)) return undo("Could not save the imported presets.");
    added.push_back(target);
  }
  // Atomic order update; writeOrder's normal replaceWithText is not a
  // transaction with our files. Take the additions back on a write failure.
  juce::Array<juce::var> ids;
  for (const auto& id : order) ids.add(id);
  juce::TemporaryFile orderTemp(orderFile());
  if (!orderTemp.getFile().replaceWithText(juce::JSON::toString(juce::var(ids))) ||
      !orderTemp.overwriteTargetFileWithTemporary())
    return undo("Could not save the imported preset order.");
  if (!incoming.empty() && !sets.replace(next)) {
    const bool restored = previousOrder.existsAsFile() ? previousOrder.replaceFileIn(orderFile())
                                                       : orderFile().deleteFile();
    return undo(restored ? "Setlists changed or could not be saved. Try importing again."
                         : "Could not save setlists or restore the preset order.");
  }
  return juce::Result::ok();
}
