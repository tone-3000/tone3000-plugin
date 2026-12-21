// Maintainer tool for .t3kpreset files (not part of any shipped build).
//
//   PresetTool info <file-or-dir>      framing, id, name, size per preset
//   PresetTool migrate <dir>           rewrite every preset in the v2 framing
//                                      (PresetFile.h) under its readable
//                                      filename, keeping its id, with its
//                                      parameter ids (LegacyParamIds.h) and
//                                      chain snapshot
//                                      (ChainSnapshotMigration.h) current
//   PresetTool rename <file> <name>    change a preset's display name (and
//                                      filename), keeping its id
//   PresetTool assets <dir>            name every stored artwork and avatar
//                                      by the host TONE3000 serves it from
//   PresetTool refresh <dir>           fetch every stored TONE3000 tone again
//                                      and store it as the API has it now
//
// `refresh` needs a TONE3000 credential in the environment, T3K_API_TOKEN (an
// access token or a secret key; it is sent only to the API origin), and
// honours T3K_API_DOMAIN like the plugin. It applies the plugin's own rule
// for a tone it fetches again (TONE3000Processor::refreshToneMetadata): the
// fresh payload wholesale, with the stored models kept, so each block keeps
// playing the model it was saved with, and without the fetching account's
// own favorite. Local-file blocks are left alone. A
// tone that cannot be fetched keeps what it has and fails the run. HTTPS here
// is the platform's own (this target builds without curl), so run it on
// macOS or Windows.
//
// `migrate` keeps resources/factory-presets in the shipped form: every file
// in the v2 framing, named after its display name, with its id inside,
// current parameter ids and a chain snapshot in the current shape. A legacy
// <uuid>.t3kpreset keeps that uuid as its id (the same rule the plugin
// applies), so "factory:<uuid>" references in users' DAW projects and
// order.json files keep resolving after the rename.
// Idempotent: a file already in that form is left alone. Safe on a user's
// Presets folder too, though the plugin migrates those lazily on its own.
// Build: cmake --build build --target PresetTool
#include "ChainSnapshotMigration.h"
#include "LegacyParamIds.h"
#include "PresetFile.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

namespace presetfile = t3k::presetfile;

namespace {

int usage() {
  std::fprintf(stderr,
               "usage:\n"
               "  PresetTool info <file-or-dir>\n"
               "  PresetTool migrate <dir>\n"
               "  PresetTool rename <file> <name>\n"
               "  PresetTool assets <dir>\n"
               "  PresetTool refresh <dir>      (T3K_API_TOKEN in the environment)\n");
  return 2;
}

juce::Array<juce::File> presetsIn(const juce::File& target) {
  juce::Array<juce::File> files;
  if (target.isDirectory())
    files = target.findChildFiles(juce::File::findFiles, false,
                                  "*" + juce::String(presetfile::kExtension));
  else if (target.existsAsFile())
    files.add(target);
  std::sort(files.begin(), files.end());
  return files;
}

int info(const juce::File& target) {
  const auto files = presetsIn(target);
  if (files.isEmpty()) {
    std::fprintf(stderr, "no presets at %s\n", target.getFullPathName().toRawUTF8());
    return 1;
  }
  for (const auto& file : files) {
    const presetfile::Header header = presetfile::readHeader(file);
    if (!header.valid) {
      std::printf("%-40s  INVALID\n", file.getFileName().toRawUTF8());
      continue;
    }
    std::printf("%-40s  %s  id=%s  name=\"%s\"  %lld bytes\n", file.getFileName().toRawUTF8(),
                header.legacy ? "v1" : "v2",
                header.id.isEmpty() ? "(stem)" : header.id.toRawUTF8(), header.name.toRawUTF8(),
                static_cast<long long>(file.getSize()));
  }
  return 0;
}

int migrate(const juce::File& dir) {
  if (!dir.isDirectory()) {
    std::fprintf(stderr, "not a directory: %s\n", dir.getFullPathName().toRawUTF8());
    return 1;
  }
  int failures = 0;
  for (const auto& file : presetsIn(dir)) {
    const juce::String stem = file.getFileNameWithoutExtension();
    const presetfile::Header header = presetfile::readHeader(file);
    if (!header.valid) {
      std::fprintf(stderr, "skip (unreadable): %s\n", file.getFileName().toRawUTF8());
      ++failures;
      continue;
    }
    juce::ValueTree preset = presetfile::read(file);
    if (!preset.isValid()) {
      std::fprintf(stderr, "skip (bad body): %s\n", file.getFileName().toRawUTF8());
      ++failures;
      continue;
    }
    // Same rules as PresetManager: a missing id is the stem (a legacy uuid
    // file keeps the exact id it has always had), the name is the stored
    // one or, failing that, the stem.
    const juce::String id = header.id.isEmpty() ? stem : header.id;
    const juce::String name = header.name.isEmpty() ? stem : header.name;
    preset.setProperty("id", id, nullptr);
    preset.setProperty("name", name, nullptr);
    const int renamedIds =
        t3k::legacy_ids::migrateParamIds(preset.getChildWithName("Params"), "id");

    // Same conversion the plugin applies when it restores a snapshot.
    const juce::ValueTree stored = preset.getChildWithName("ChainSnapshot");
    const juce::ValueTree snapshot = chain_snapshot::migrated(stored);
    const bool snapshotConverted = stored.isValid() && snapshot != stored;
    if (snapshotConverted) {
      const int at = preset.indexOf(stored);
      preset.removeChild(at, nullptr);
      preset.addChild(snapshot, at, nullptr);
    }

    const juce::File target = presetfile::uniqueFile(dir, presetfile::sanitizeStem(name), file);
    if (!header.legacy && renamedIds == 0 && !snapshotConverted && target == file &&
        target.getFileName() == file.getFileName()) {
      std::printf("ok        %s\n", file.getFileName().toRawUTF8());
      continue;
    }
    if (!presetfile::write(target, preset)) {
      std::fprintf(stderr, "FAILED to write %s\n", target.getFullPathName().toRawUTF8());
      ++failures;
      continue;
    }
    if (target != file && !file.deleteFile()) {
      std::fprintf(stderr, "FAILED to remove %s\n", file.getFullPathName().toRawUTF8());
      ++failures;
      continue;
    }
    if (target == file && target.getFileName() != file.getFileName())
      file.moveFileTo(target);  // case-only spelling change
    std::printf("migrated  %s -> %s  (id=%s, %d parameter ids renamed%s)\n",
                file.getFileName().toRawUTF8(), target.getFileName().toRawUTF8(), id.toRawUTF8(),
                renamedIds, snapshotConverted ? ", chain snapshot converted" : "");
  }
  return failures == 0 ? 0 : 1;
}

int renamePreset(const juce::File& file, const juce::String& name) {
  juce::ValueTree preset = presetfile::read(file);
  if (!preset.isValid()) {
    std::fprintf(stderr, "unreadable: %s\n", file.getFullPathName().toRawUTF8());
    return 1;
  }
  if (name.trim().isEmpty()) {
    std::fprintf(stderr, "empty name\n");
    return 2;
  }
  // Same rule as PresetManager::rename: the name changes inside and the
  // file follows it; the id (the stem for a file without one) stays.
  if (preset.getProperty("id").toString().isEmpty())
    preset.setProperty("id", file.getFileNameWithoutExtension(), nullptr);
  preset.setProperty("name", name.trim(), nullptr);
  const juce::File target =
      presetfile::uniqueFile(file.getParentDirectory(), presetfile::sanitizeStem(name.trim()), file);
  if (!presetfile::write(target, preset)) {
    std::fprintf(stderr, "FAILED to write %s\n", target.getFullPathName().toRawUTF8());
    return 1;
  }
  if (target != file && !file.deleteFile()) {
    std::fprintf(stderr, "FAILED to remove %s\n", file.getFullPathName().toRawUTF8());
    return 1;
  }
  std::printf("renamed   %s -> %s\n", file.getFileName().toRawUTF8(), target.getFileName().toRawUTF8());
  return 0;
}

// TONE3000 serves artwork and avatars from its assets host, one flat folder
// of file names; a URL of its storage API redirects there. A preset holds
// each tone as the API returned it, so its pictures are named by whichever
// host that was. Returns how many URLs changed.
int rehostAssets(juce::ValueTree node) {
  static const char* const kAssets = "https://assets.tone3000.com/";
  static const char* const kStorage[] = {"https://api.tone3000.com/storage/v1/object/public/images/",
                                         "https://api.tone3000.com/storage/v1/object/public/avatars/"};
  int changed = 0;
  for (int i = 0; i < node.getNumProperties(); ++i) {
    const juce::Identifier name = node.getPropertyName(i);
    if (!node[name].isString()) continue;
    const juce::String before = node[name].toString();
    juce::String after = before;
    for (const auto* storage : kStorage) {
      for (int at = after.indexOf(storage); at >= 0; at = after.indexOf(at + 1, storage)) ++changed;
      after = after.replace(storage, kAssets);
    }
    if (after != before) node.setProperty(name, after, nullptr);
  }
  for (auto child : node) changed += rehostAssets(child);
  return changed;
}

int assets(const juce::File& dir) {
  if (!dir.isDirectory()) {
    std::fprintf(stderr, "not a directory: %s\n", dir.getFullPathName().toRawUTF8());
    return 1;
  }
  int failures = 0;
  for (const auto& file : presetsIn(dir)) {
    juce::ValueTree preset = presetfile::read(file);
    if (!preset.isValid()) {
      std::fprintf(stderr, "skip (unreadable): %s\n", file.getFileName().toRawUTF8());
      ++failures;
      continue;
    }
    const int changed = rehostAssets(preset);
    if (changed == 0) {
      std::printf("ok        %s\n", file.getFileName().toRawUTF8());
      continue;
    }
    if (!presetfile::write(file, preset)) {
      std::fprintf(stderr, "FAILED to write %s\n", file.getFullPathName().toRawUTF8());
      ++failures;
      continue;
    }
    std::printf("rehosted  %s  (%d URLs)\n", file.getFileName().toRawUTF8(), changed);
  }
  return failures == 0 ? 0 : 1;
}

// The tone as GET /api/v1/tones/<id> has it now; void (with the reason in
// `error`) when it cannot be fetched.
juce::var fetchTone(const juce::String& origin, const juce::String& token, int toneId, juce::String& error) {
  int status = 0;
  const auto stream = juce::URL(origin + "/api/v1/tones/" + juce::String(toneId))
                          .createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                                                 .withExtraHeaders("Authorization: Bearer " + token)
                                                 .withConnectionTimeoutMs(20'000)
                                                 .withStatusCode(&status));
  if (stream == nullptr) {
    error = "no response";
    return {};
  }
  const juce::var tone = juce::JSON::parse(stream->readEntireStreamAsString());
  if (status != 200 || static_cast<int>(tone["id"]) != toneId) {
    error = "HTTP " + juce::String(status);
    return {};
  }
  return tone;
}

// Every block holding a TONE3000 tone, anywhere in the preset.
void collectToneBlocks(const juce::ValueTree& node, std::vector<juce::ValueTree>& blocks) {
  if (node.hasProperty("toneJson")) blocks.push_back(node);
  for (const auto& child : node) collectToneBlocks(child, blocks);
}

int refresh(const juce::File& dir) {
  if (!dir.isDirectory()) {
    std::fprintf(stderr, "not a directory: %s\n", dir.getFullPathName().toRawUTF8());
    return 1;
  }
  const juce::String token = juce::SystemStats::getEnvironmentVariable("T3K_API_TOKEN", {}).trim();
  if (token.isEmpty()) {
    std::fprintf(stderr, "T3K_API_TOKEN is not set\n");
    return 2;
  }
  const juce::String origin =
      juce::SystemStats::getEnvironmentVariable("T3K_API_DOMAIN", "https://www.tone3000.com").trim();

  std::map<int, juce::var> fetched;  // one request per tone, however many blocks hold it
  int failures = 0;
  for (const auto& file : presetsIn(dir)) {
    juce::ValueTree preset = presetfile::read(file);
    if (!preset.isValid()) {
      std::fprintf(stderr, "skip (unreadable): %s\n", file.getFileName().toRawUTF8());
      ++failures;
      continue;
    }
    std::vector<juce::ValueTree> blocks;
    collectToneBlocks(preset, blocks);
    int changed = 0, unfetched = 0;
    for (auto& block : blocks) {
      const juce::var stored = juce::JSON::parse(block["toneJson"].toString());
      const int toneId = stored["id"];
      if (toneId == 0 || static_cast<bool>(stored["local"])) continue;
      if (fetched.count(toneId) == 0) {
        juce::String error;
        fetched[toneId] = fetchTone(origin, token, toneId, error);
        if (!fetched[toneId].isObject()) {
          std::fprintf(stderr, "FAILED to fetch tone %d (%s): %s\n", toneId, error.toRawUTF8(),
                       stored["title"].toString().toRawUTF8());
          ++failures;
        }
      }
      if (!fetched[toneId].isObject()) {
        ++unfetched;
        continue;
      }
      juce::var merged = fetched[toneId].clone();
      merged.getDynamicObject()->setProperty("models", stored["models"]);
      // A preset is for whoever opens it: the fetching account's own
      // favorite is not theirs.
      merged.getDynamicObject()->setProperty("is_favorite", false);
      const juce::String mergedJson = juce::JSON::toString(merged);
      if (mergedJson == block["toneJson"].toString()) continue;
      block.setProperty("toneJson", mergedJson, nullptr);
      ++changed;
    }
    if (changed == 0) {
      std::printf("%s %s\n", unfetched > 0 ? "stale    " : "ok       ", file.getFileName().toRawUTF8());
      continue;
    }
    if (!presetfile::write(file, preset)) {
      std::fprintf(stderr, "FAILED to write %s\n", file.getFullPathName().toRawUTF8());
      ++failures;
      continue;
    }
    std::printf("refreshed %s  (%d of %d tones)\n", file.getFileName().toRawUTF8(), changed,
                static_cast<int>(blocks.size()));
  }
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3)
    return usage();
  const juce::String command(argv[1]);
  const juce::File target = juce::File::getCurrentWorkingDirectory().getChildFile(argv[2]);
  if (command == "info" && argc == 3)
    return info(target);
  if (command == "migrate" && argc == 3)
    return migrate(target);
  if (command == "refresh" && argc == 3)
    return refresh(target);
  if (command == "assets" && argc == 3)
    return assets(target);
  if (command == "rename" && argc == 4)
    return renamePreset(target, juce::String::fromUTF8(argv[3]));
  return usage();
}
