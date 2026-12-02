#include "PresetManager.h"

#include <algorithm>

namespace {
constexpr int kMaxPresets = 4096;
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

// The preset filenames of a backup, in its order, once the whole ZIP checks out.
juce::Result readBackupIndex(juce::ZipFile& zip, juce::StringArray& presets) {
  if (zip.getNumEntries() < 2 || zip.getNumEntries() > kMaxPresets + 1)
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
        entry->uncompressedSize > (name == kManifest ? 1024 * 1024 : kMaxPresetBytes) ||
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
  if (manifest.getProperty("format", "").toString() != "TONE3000 user preset backup" ||
      static_cast<int>(manifest.getProperty("version", 0)) != 1 || files == nullptr ||
      files->isEmpty() || files->size() != zip.getNumEntries() - 1)
    return fail("The backup index is invalid or uses an unsupported version.");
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

juce::Result PresetManager::exportBackup(const juce::File& archive) const {
  const auto all = entries();
  const auto count = std::count_if(all.begin(), all.end(), [](const Entry& e) { return !e.info.factory; });
  if (count == 0) return fail("No presets to export. Save one first.");
  if (count > kMaxPresets) return fail("Too many presets for one backup.");
  // A damaged file must not silently disappear from a backup.
  if (userDir.findChildFiles(juce::File::findFiles, false, "*.t3kpreset").size() != count)
    return fail("A user preset could not be read. The backup was not created.");

  ScratchDirectory scratch(juce::File::getSpecialLocation(juce::File::tempDirectory));
  if (scratch.dir.createDirectory().failed()) return fail("Could not create the backup folder.");
  juce::ZipFile::Builder zip;
  juce::Array<juce::var> files;
  juce::int64 total = 0;
  for (const auto& entry : all) {
    if (entry.info.factory) continue;
    if (entry.file.getSize() > kMaxPresetBytes || (total += entry.file.getSize()) > kMaxBackupBytes)
      return fail("The presets are too large for one backup.");
    auto tree = t3k::presetfile::read(entry.file);
    if (!validPreset(tree)) return fail("Could not read preset: " + entry.info.name);
    // Pin legacy/duplicate-file ids before changing filenames inside the ZIP.
    tree.setProperty("id", entry.info.id.fromFirstOccurrenceOf("user:", false, false), nullptr);
    tree.setProperty("name", entry.info.name, nullptr);
    const auto filename = juce::String(files.size() + 1).paddedLeft('0', 4) + " " +
                          t3k::presetfile::sanitizeStem(entry.info.name) + kFileExtension;
    const auto file = scratch.dir.getChildFile(filename);
    if (!t3k::presetfile::write(file, tree)) return fail("Could not prepare preset: " + entry.info.name);
    files.add(filename);
    zip.addFile(file, 6, filename);
  }
  juce::DynamicObject::Ptr manifest = new juce::DynamicObject();
  manifest->setProperty("format", "TONE3000 user preset backup");
  manifest->setProperty("version", 1);
  manifest->setProperty("presets", files); // array order is the user/MIDI order
  const auto manifestFile = scratch.dir.getChildFile(kManifest);
  if (!manifestFile.replaceWithText(juce::JSON::toString(juce::var(manifest.get()))))
    return fail("Could not write the backup index.");
  zip.addFile(manifestFile, 6, kManifest);
  juce::TemporaryFile output(archive);
  {
    juce::FileOutputStream stream(output.getFile());
    if (!stream.openedOk() || !zip.writeToStream(stream, nullptr)) return fail("Could not write the backup ZIP.");
    stream.flush();
    if (stream.getStatus().failed()) return fail("Could not finish writing the backup ZIP.");
  }
  return output.overwriteTargetFileWithTemporary() ? juce::Result::ok() : fail("Could not save the backup ZIP.");
}

juce::Result PresetManager::importPresets(const juce::Array<juce::File>& files) const {
  // Stage on the store's volume so commits are renames. Nothing is added
  // until every preset has been read and validated.
  if (userDir.createDirectory().failed()) return fail("Could not open the presets folder.");
  ScratchDirectory scratch(userDir);
  if (scratch.dir.createDirectory().failed()) return fail("Could not create the import folder.");
  std::set<juce::String> usedNames;
  juce::StringArray order;
  for (const auto& entry : entries()) {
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
    return true;
  };

  for (const auto& file : files) {
    // A preset file opens with its own magic; anything else has to be a backup.
    if (t3k::presetfile::readHeader(file).valid) {
      if (file.getSize() > kMaxPresetBytes) return fail("The preset is too large.");
      const auto tree = t3k::presetfile::read(file);
      if (!validPreset(tree)) return fail("The preset is invalid.");
      if (!stage(tree)) return fail("Could not stage the imported presets.");
      continue;
    }
    juce::ZipFile zip(file);
    juce::StringArray presets;
    if (const auto index = readBackupIndex(zip, presets); index.failed()) return index;
    for (const auto& filename : presets) {
      const int entry = zip.getIndexOfFileName(filename);
      std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(entry));
      if (!input) return fail("Could not read a preset from the ZIP.");
      const auto source = scratch.dir.getChildFile("source.tmp");
      {
        juce::FileOutputStream stream(source);
        const auto size = zip.getEntry(entry)->uncompressedSize;
        if (!stream.openedOk() || stream.writeFromInputStream(*input, size + 1) != size)
          return fail("A preset in the backup is truncated or corrupt.");
        stream.flush();
        if (stream.getStatus().failed()) return fail("Could not unpack the backup.");
      }
      const auto tree = t3k::presetfile::read(source);
      source.deleteFile();
      if (!validPreset(tree)) return fail("The backup contains an invalid preset.");
      if (!stage(tree)) return fail("Could not stage the imported presets.");
    }
  }

  std::vector<juce::File> added;
  auto undo = [&](const juce::String& message) {
    for (const auto& preset : added) preset.deleteFile();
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
  return juce::Result::ok();
}
