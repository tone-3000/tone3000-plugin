#include "PresetManager.h"
#include "StoreLock.h"
#include "chain_test_helpers.h"
#include "../../plugin/ui/services/UiPrefs.h"

#include <gtest/gtest.h>
#include <thread>

namespace {
struct TempDir {
  juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("t3k-backup-test-" + juce::Uuid().toString());
  TempDir() { dir.createDirectory(); }
  ~TempDir() { dir.deleteRecursively(); }
};

juce::ValueTree preset(int marker) {
  juce::ValueTree tree("T3KPreset");
  tree.setProperty("schemaVersion", 1, nullptr);
  juce::ValueTree chain("ChainSnapshot");
  juce::ValueTree block("Block");
  const char data[] = {0, 1, 2, 3, 127, -1};
  block.setProperty("modelData", juce::MemoryBlock(data, sizeof(data)), nullptr);
  block.setProperty("irData", juce::MemoryBlock(data, sizeof(data)), nullptr);
  block.setProperty("marker", marker, nullptr);
  chain.appendChild(block, nullptr);
  tree.appendChild(chain, nullptr);
  tree.appendChild(juce::ValueTree("Params"), nullptr);
  return tree;
}

void writeZip(const juce::File& target, const juce::String& manifest,
              const std::vector<std::pair<juce::String, juce::File>>& files) {
  juce::ZipFile::Builder zip;
  auto json = std::make_unique<juce::MemoryInputStream>(manifest.toRawUTF8(), manifest.getNumBytesAsUTF8(), true);
  zip.addEntry(std::move(json), 6, "backup.json", juce::Time::getCurrentTime());
  for (const auto& item : files) zip.addFile(item.second, 6, item.first);
  juce::FileOutputStream out(target);
  ASSERT_TRUE(out.openedOk());
  ASSERT_TRUE(zip.writeToStream(out, nullptr));
}

TEST(PresetBackupTest, RoundTripPreservesDataAndOrderExcludesFactory) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto a = source.save("Amp", preset(1));
  const auto b = source.save("Boost", preset(2));
  ASSERT_TRUE(source.move(b.id, -1));
  auto factory = preset(3);
  factory.setProperty("id", "factory-test", nullptr);
  const auto factoryDir = source.userPresetsDir().getChildFile("Factory");
  factoryDir.createDirectory();
  ASSERT_TRUE(t3k::presetfile::write(factoryDir.getChildFile("Factory.t3kpreset"), factory));
  const auto archive = tmp.dir.getChildFile("backup.zip");
  ASSERT_TRUE(source.exportBackup(archive).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  const auto list = dest.list();
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].name, "Boost");
  EXPECT_EQ(list[1].name, "Amp");
  EXPECT_NE(list[0].id, b.id);
  EXPECT_NE(list[1].id, a.id);
  for (size_t i = 0; i < list.size(); ++i) {
    const auto old = source.load(i == 0 ? b.id : a.id).getChildWithName("ChainSnapshot");
    const auto restored = dest.load(list[i].id).getChildWithName("ChainSnapshot");
    EXPECT_TRUE(old.isEquivalentTo(restored));
  }
}

TEST(PresetBackupTest, ImportKeepsExistingAndRepeatedImportsAreCopies) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  source.save("Lead", preset(1));
  const auto archive = tmp.dir.getChildFile("backup.zip");
  ASSERT_TRUE(source.exportBackup(archive).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto original = dest.save("Lead", preset(99));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  const auto list = dest.list();
  ASSERT_EQ(list.size(), 3u);
  EXPECT_EQ(list[0].id, original.id);
  EXPECT_EQ(list[1].name, "Lead (2)");
  EXPECT_EQ(list[2].name, "Lead (3)");
  EXPECT_EQ(static_cast<int>(dest.load(original.id).getChildWithName("ChainSnapshot").getChild(0).getProperty("marker")), 99);
}

TEST(PresetBackupTest, InvalidLaterPresetDoesNotImportEarlierOne) {
  TempDir tmp;
  const auto valid = tmp.dir.getChildFile("valid.t3kpreset");
  ASSERT_TRUE(t3k::presetfile::write(valid, preset(1)));
  const auto bad = tmp.dir.getChildFile("bad.t3kpreset");
  bad.replaceWithText("not a preset");
  const auto archive = tmp.dir.getChildFile("bad.zip");
  writeZip(archive, R"({"format":"TONE3000 user preset backup","version":1,"presets":["a.t3kpreset","b.t3kpreset"]})",
           {{"a.t3kpreset", valid}, {"b.t3kpreset", bad}});
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto original = dest.save("Existing", preset(9));
  const auto order = dest.userPresetsDir().getChildFile("order.json");
  order.replaceWithText("[\"" + original.id + "\"]");
  const auto before = order.loadFileAsString();
  EXPECT_TRUE(dest.importPresets(archive).failed());
  ASSERT_EQ(dest.list().size(), 1u);
  EXPECT_EQ(dest.list()[0].id, original.id);
  EXPECT_EQ(order.loadFileAsString(), before);
}

TEST(PresetBackupTest, RejectsIncorrectDeclaredPresetSize) {
  TempDir tmp;
  const auto file = tmp.dir.getChildFile("a.t3kpreset");
  ASSERT_TRUE(t3k::presetfile::write(file, preset(1)));
  const auto archive = tmp.dir.getChildFile("size.zip");
  writeZip(archive, R"({"format":"TONE3000 user preset backup","version":1,"presets":["a.t3kpreset"]})",
           {{file.getFileName(), file}});
  PresetManager dest(tmp.dir.getChildFile("dest"));
  // JUCE writes the preset last, with no extra fields or ZIP comment.
  const auto header = archive.getSize() - 22 - 46 - file.getFileName().length();
  for (int delta : {-1, 1}) {
    {
      juce::FileOutputStream out(archive);
      ASSERT_TRUE(out.setPosition(header + 24)); // Uncompressed size in the central directory.
      ASSERT_TRUE(out.writeInt(static_cast<int>(file.getSize()) + delta));
    }
    EXPECT_TRUE(dest.importPresets(archive).getErrorMessage().contains("truncated or corrupt"));
    EXPECT_TRUE(dest.list().empty());
  }
}

TEST(PresetBackupTest, RejectsTraversalDuplicateEntriesAndUnsupportedVersion) {
  TempDir tmp;
  const auto file = tmp.dir.getChildFile("valid.t3kpreset");
  ASSERT_TRUE(t3k::presetfile::write(file, preset(1)));
  const auto manifest = R"({"format":"TONE3000 user preset backup","version":1,"presets":["a.t3kpreset"]})";
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto traversal = tmp.dir.getChildFile("traversal.zip");
  writeZip(traversal, manifest, {{"../a.t3kpreset", file}});
  EXPECT_TRUE(dest.importPresets(traversal).failed());
  EXPECT_FALSE(tmp.dir.getChildFile("a.t3kpreset").exists());
  const auto duplicate = tmp.dir.getChildFile("duplicate.zip");
  writeZip(duplicate, manifest, {{"a.t3kpreset", file}, {"a.t3kpreset", file}});
  EXPECT_TRUE(dest.importPresets(duplicate).failed());
  const auto version = tmp.dir.getChildFile("version.zip");
  writeZip(version, R"({"format":"TONE3000 user preset backup","version":2,"presets":["a.t3kpreset"]})", {{"a.t3kpreset", file}});
  EXPECT_TRUE(dest.importPresets(version).failed());
  EXPECT_TRUE(dest.list().empty());
}

TEST(PresetBackupTest, EmptyStoreAndCorruptUserFileDoNotProduceBackup) {
  TempDir tmp;
  PresetManager store(tmp.dir.getChildFile("store"));
  const auto archive = tmp.dir.getChildFile("backup.zip");
  EXPECT_TRUE(store.exportBackup(archive).failed());
  store.save("Good", preset(1));
  store.userPresetsDir().getChildFile("Bad.t3kpreset").replaceWithText("bad");
  EXPECT_TRUE(store.exportBackup(archive).failed());
  EXPECT_FALSE(archive.exists());
}

TEST(PresetBackupTest, LegacyFileKeepsNameAndDataInBackup) {
  TempDir tmp;
  PresetManager store(tmp.dir.getChildFile("store"));
  store.userPresetsDir().createDirectory();
  const auto file = store.userPresetsDir().getChildFile("legacy-id.t3kpreset");
  {
    juce::FileOutputStream out(file);
    out.write("T3KB", 4);
    auto tree = preset(7);
    tree.setProperty("name", "Legacy", nullptr);
    tree.writeToStream(out);
  }
  const auto archive = tmp.dir.getChildFile("backup.zip");
  ASSERT_TRUE(store.exportBackup(archive).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  ASSERT_EQ(dest.list().size(), 1u);
  EXPECT_EQ(dest.list()[0].name, "Legacy");
  EXPECT_TRUE(dest.load(dest.list()[0].id).getChildWithName("ChainSnapshot").isEquivalentTo(preset(7).getChildWithName("ChainSnapshot")));
}

TEST(PresetBackupTest, SinglePresetFileIsAddedAsACopy) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto lead = source.save("Lead", preset(1));
  const auto file = source.userPresetsDir().getChildFile("Lead.t3kpreset");
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto original = dest.save("Lead", preset(99));
  ASSERT_TRUE(dest.importPresets(file).wasOk());
  const auto list = dest.list();
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].id, original.id);
  EXPECT_EQ(list[1].name, "Lead (2)");
  EXPECT_NE(list[1].id, lead.id);
  EXPECT_TRUE(dest.load(list[1].id).getChildWithName("ChainSnapshot").isEquivalentTo(
      preset(1).getChildWithName("ChainSnapshot")));
  EXPECT_TRUE(file.existsAsFile());
}

TEST(PresetBackupTest, SeveralFilesAreAddedInOrderOrNotAtAll) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  source.save("Amp", preset(1));
  source.save("Boost", preset(2));
  const auto amp = source.userPresetsDir().getChildFile("Amp.t3kpreset");
  const auto boost = source.userPresetsDir().getChildFile("Boost.t3kpreset");
  const auto bad = tmp.dir.getChildFile("bad.t3kpreset");
  ASSERT_TRUE(bad.replaceWithText("not a preset"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  EXPECT_TRUE(dest.importPresets({boost, bad}).failed());
  EXPECT_TRUE(dest.list().empty());
  ASSERT_TRUE(dest.importPresets({boost, amp}).wasOk());
  const auto list = dest.list();
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].name, "Boost");
  EXPECT_EQ(list[1].name, "Amp");
}

TEST(PresetBackupTest, RejectsAFileThatIsNeitherAPresetNorABackup) {
  TempDir tmp;
  const auto file = tmp.dir.getChildFile("notes.t3kpreset");
  ASSERT_TRUE(file.replaceWithText("not a preset"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  EXPECT_TRUE(dest.importPresets(file).failed());
  EXPECT_TRUE(dest.list().empty());
}

juce::String concert(const juce::String& verse, const juce::String& chorus) {
  return R"([{"name":"Festival","programByPosition":true,"cueTimesMs":[0,-1,32500],"slots":[{"id":")" + verse +
         R"(","name":"Old name"},{"id":")" + chorus + R"(","name":"Chorus"},{"id":")" +
         verse + R"(","name":"Old name"}]}])";
}

juce::var backupIndex(const juce::File& archive) {
  juce::ZipFile zip(archive);
  const int index = zip.getIndexOfFileName("backup.json");
  if (index < 0) return {};
  std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(index));
  return input ? juce::JSON::parse(input->readEntireStreamAsString()) : juce::var{};
}

// No VST3 SDK or vendor binary is needed to move a sound between libraries.
TEST(PresetBackupTest, OfflineRoundTripKeepsEveryInsertAndListsVst3sOnce) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  auto sound = preset(1);
  auto chain = sound.getChildWithName("ChainSnapshot");
  int position = 0;
  for (const auto* tag : {"HeadChainBlocks", "ChainBlocks", "RightChainBlocks", "TailChainBlocks"}) {
    juce::ValueTree lane(tag);
    juce::ValueTree slot("ChainBlock");
    slot.setProperty("type", "insert", nullptr);
    slot.setProperty("effectType", "vst3", nullptr);
    slot.setProperty("pluginName", position == 2 ? "Cabinet" : "Bass Foundry", nullptr);
    slot.setProperty("pluginKey", position == 2 ? "ab-20" : "cd-31", nullptr);
    slot.setProperty("enabled", position != 2, nullptr);
    const unsigned char bytes[] = {0, 255, static_cast<unsigned char>(position++), 0, 123};
    slot.setProperty("pluginState", juce::MemoryBlock(bytes, sizeof(bytes)), nullptr);
    slot.setProperty("mix", 0.25 * position, nullptr);
    lane.appendChild(slot, nullptr);
    chain.appendChild(lane, nullptr);
  }
  auto left = chain.getChildWithName("ChainBlocks");
  juce::ValueTree delay("ChainBlock");
  delay.setProperty("type", "insert", nullptr);
  delay.setProperty("effectType", "delay", nullptr);
  delay.setProperty("fxTime", 312.5, nullptr);
  left.appendChild(delay, nullptr);
  for (const auto* format : {"AU", "LV2", "LADSPA"}) {
    auto other = left.getChild(0).createCopy();
    other.setProperty("effectType", "plugin", nullptr);
    other.setProperty("pluginFormat", format, nullptr);
    other.setProperty("pluginName", "Echo", nullptr);
    other.setProperty("id", juce::String("echo-") + format, nullptr);
    left.appendChild(other, nullptr);
  }
  // A transfer-only build must also retain settings it does not understand.
  juce::ValueTree future("ChainBlock");
  future.setProperty("type", "insert", nullptr);
  future.setProperty("effectType", "future", nullptr);
  future.appendChild(juce::ValueTree("Extra").setProperty("depth", 0.73, nullptr), nullptr);
  left.appendChild(future, nullptr);

  const auto original = source.save("Stage", sound);
  const auto archive = tmp.dir.getChildFile("one.zip");
  juce::String warning;
  ASSERT_TRUE(source.exportBackup(archive, {}, &warning).wasOk());
  EXPECT_TRUE(warning.isEmpty());
  const auto index = backupIndex(archive);
  EXPECT_EQ(static_cast<int>(index["version"]), 1);
  EXPECT_EQ(juce::ZipFile(archive).getNumEntries(), 2);
  ASSERT_EQ(index["otherPlugins"].size(), 3);
  EXPECT_EQ(index["otherPlugins"][0].toString(), "AU / Echo");
  EXPECT_EQ(index["otherPlugins"][1].toString(), "LADSPA / Echo");
  EXPECT_EQ(index["otherPlugins"][2].toString(), "LV2 / Echo");
  ASSERT_EQ(index["requiredVst3"].size(), 2);
  EXPECT_EQ(index["requiredVst3"][0].toString(), "Bass Foundry");
  EXPECT_EQ(index["requiredVst3"][1].toString(), "Cabinet");
  EXPECT_FALSE(index.hasProperty("pluginState"));

  PresetManager relay(tmp.dir.getChildFile("relay"));
  ASSERT_TRUE(relay.importPresets(archive).wasOk());
  ASSERT_EQ(relay.list().size(), 1u);
  const auto copy = relay.list().front().id;
  EXPECT_NE(original.id, copy);
  EXPECT_TRUE(chain.isEquivalentTo(relay.load(copy).getChildWithName("ChainSnapshot")));
  const auto second = tmp.dir.getChildFile("two.zip");
  ASSERT_TRUE(relay.exportBackup(second, concert(copy, copy)).wasOk());
  const auto secondIndex = backupIndex(second);
  EXPECT_EQ(static_cast<int>(secondIndex["version"]), 2);
  EXPECT_EQ(secondIndex["requiredVst3"], index["requiredVst3"]);
  PresetManager dest(tmp.dir.getChildFile("dest"));
  juce::String restored;
  ASSERT_TRUE(dest.importPresets(second, {{}, [&](const juce::String& s) {
    restored = s;
    return true;
  }}).wasOk());
  ASSERT_EQ(dest.list().size(), 1u);
  const auto id = dest.list().front().id;
  EXPECT_EQ(juce::JSON::parse(restored)[0]["slots"][2]["id"].toString(), id);
  EXPECT_TRUE(chain.isEquivalentTo(dest.load(id).getChildWithName("ChainSnapshot")));
}

TEST(PresetBackupTest, OptionalChecklistCannotCrowdOutTheLibrary) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  auto sound = preset(1);
  juce::ValueTree lane("ChainBlocks");
  const auto prefix = juce::String::repeatedString(juce::String::fromUTF8("\xe2\x99\xab"), 120);
  for (int i = 0; i < 3000; ++i) {
    juce::ValueTree slot("ChainBlock");
    slot.setProperty("type", "insert", nullptr);
    slot.setProperty("effectType", "vst3", nullptr);
    slot.setProperty("pluginName", prefix + juce::String(i), nullptr);
    lane.appendChild(slot, nullptr);
  }
  sound.getChildWithName("ChainSnapshot").appendChild(lane, nullptr);
  source.save("Large", sound);
  const auto archive = tmp.dir.getChildFile("large.zip");
  ASSERT_TRUE(source.exportBackup(archive).wasOk());
  EXPECT_FALSE(backupIndex(archive).hasProperty("requiredVst3"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  ASSERT_EQ(dest.list().size(), 1u);
  const auto chain = dest.load(dest.list().front().id).getChildWithName("ChainSnapshot");
  EXPECT_TRUE(lane.isEquivalentTo(chain.getChildWithName("ChainBlocks")));
}

TEST(PresetBackupTest, IncompleteTakeWarningsRespectTheExistingIndexLimit) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  auto take = preset(1);
  take.setProperty("pluginStateIncomplete", true, nullptr);
  const auto longName = juce::String::repeatedString("x", 60000);
  for (int i = 0; i < 18; ++i)
    ASSERT_TRUE(source.save("Take " + juce::String(i) + " " + longName, take).id.isNotEmpty());

  const auto archive = tmp.dir.getChildFile("takes.zip");
  juce::String warning;
  ASSERT_TRUE(source.exportBackup(archive, {}, &warning).wasOk());
  EXPECT_TRUE(warning.contains("plug-in"));
  EXPECT_LE(warning.length(), 60);
  EXPECT_EQ(backupIndex(archive)["presets"].size(), 18);
  PresetManager dest(tmp.dir.getChildFile("dest"));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  EXPECT_EQ(dest.list().size(), 18u);
}

TEST(PresetBackupTest, IncompleteTakeWarnsAndRemainsRestorable) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  auto take = preset(1);
  take.setProperty("pluginStateIncomplete", true, nullptr);
  source.save("Encore", take);
  const auto archive = tmp.dir.getChildFile("take.zip");
  juce::String warning;
  ASSERT_TRUE(source.exportBackup(archive, {}, &warning).wasOk());
  EXPECT_TRUE(warning.contains("Encore"));
  const auto index = backupIndex(archive);
  ASSERT_EQ(index["warnings"].size(), 1);
  EXPECT_TRUE(index["warnings"][0].toString().contains("Encore"));
  EXPECT_FALSE(index.hasProperty("requiredVst3"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  ASSERT_TRUE(dest.importPresets(archive).wasOk());
  ASSERT_EQ(dest.list().size(), 1u);
  EXPECT_TRUE(static_cast<bool>(dest.load(dest.list().front().id)["pluginStateIncomplete"]));

  const auto partial = tmp.dir.getChildFile("partial.zip");
  ASSERT_TRUE(source.exportBackup(partial, "[{}]", &warning).wasOk());
  EXPECT_TRUE(warning.contains("Presets only"));
  EXPECT_TRUE(warning.contains("plug-in"));
  const auto partialIndex = backupIndex(partial);
  EXPECT_EQ(static_cast<int>(partialIndex["version"]), 1);
  EXPECT_EQ(partialIndex["warnings"].size(), 2);
}

TEST(PresetBackupTest, RestoresEachArchiveWithItsOwnIdsRepeatedPositionsAndScenes) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  auto sound = preset(1);
  auto chain = sound.getChildWithName("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp", 7, 42), nullptr);
  lane.appendChild(makeIrBlockTree("cab", 8, 43), nullptr);
  chain.appendChild(lane, nullptr);
  juce::ValueTree bank("Scenes");
  bank.appendChild(juce::ValueTree("Scene").setProperty("name", "Quiet", nullptr), nullptr);
  chain.appendChild(bank, nullptr);
  const auto a = source.save("Verse", sound);
  const auto b = source.save("Chorus", preset(2));
  const auto archive = tmp.dir.getChildFile("show.zip");
  const auto result = source.exportBackup(archive, concert(a.id, b.id));
  ASSERT_TRUE(result.wasOk()) << result.getErrorMessage();
  ASSERT_TRUE(source.userPresetsDir().deleteRecursively());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto old = dest.save("Verse", preset(99));
  juce::String snapshot = R"([{"name":"festival","slots":[],"extra":"kept"}])";
  const auto imported = dest.importPresets({archive, archive}, {snapshot, [&](const juce::String& next) {
    snapshot = next;
    return true;
  }});
  ASSERT_TRUE(imported.wasOk()) << imported.getErrorMessage();
  const auto lists = juce::JSON::parse(snapshot);
  ASSERT_EQ(lists.size(), 3);
  EXPECT_EQ(lists[0]["extra"].toString(), "kept");
  EXPECT_EQ(lists[1]["name"].toString(), "Festival (2)");
  EXPECT_EQ(lists[2]["name"].toString(), "Festival (3)");
  EXPECT_NE(lists[1]["slots"][0]["id"].toString(), lists[2]["slots"][0]["id"].toString());
  for (int i = 1; i <= 2; ++i) {
    EXPECT_TRUE(static_cast<bool>(lists[i]["programByPosition"]));
    const auto& times = lists[i]["cueTimesMs"];
    ASSERT_EQ(times.size(), 3);
    EXPECT_EQ(static_cast<int>(times[0]), 0);
    EXPECT_EQ(static_cast<int>(times[1]), -1);
    EXPECT_EQ(static_cast<int>(times[2]), 32500);
    const auto& slots = lists[i]["slots"];
    ASSERT_EQ(slots.size(), 3);
    const auto verse = slots[0]["id"].toString();
    EXPECT_NE(verse, old.id);
    EXPECT_NE(verse, a.id);
    EXPECT_EQ(slots[2]["id"].toString(), verse);
    EXPECT_EQ(slots[0]["name"].toString(), "Verse (" + juce::String(i + 1) + ")");
    EXPECT_TRUE(chain.isEquivalentTo(dest.load(verse).getChildWithName("ChainSnapshot")));
    EXPECT_EQ(dest.load(slots[1]["id"].toString())["name"].toString(), slots[1]["name"].toString());
  }
}

TEST(PresetBackupTest, FactoryOnlySetNeedsNoFactoryFolderOnDestination) {
  TempDir tmp;
  const auto factory = juce::File(T3K_TEST_FILES_DIR).getParentDirectory().getParentDirectory()
                           .getChildFile("resources/factory-presets");
  PresetManager source(tmp.dir.getChildFile("source"), factory);
  const auto shipped = source.list();
  ASSERT_GE(shipped.size(), 3u);
  const auto archive = tmp.dir.getChildFile("factory.zip");
  const auto result = source.exportBackup(archive, concert(shipped[1].id, shipped[0].id));
  ASSERT_TRUE(result.wasOk()) << result.getErrorMessage();
  PresetManager dest(tmp.dir.getChildFile("dest"));
  juce::String snapshot;
  ASSERT_TRUE(dest.importPresets(archive, {{}, [&](const juce::String& next) {
    snapshot = next;
    return true;
  }}).wasOk());
  const auto restored = dest.list();
  ASSERT_EQ(restored.size(), 2u);
  EXPECT_FALSE(restored[0].factory);
  const auto lists = juce::JSON::parse(snapshot);
  EXPECT_EQ(lists[0]["slots"][0]["id"].toString(), restored[1].id);
  EXPECT_EQ(lists[0]["slots"][0]["name"].toString(), shipped[1].name);
}

TEST(PresetBackupTest, MissingModelAndDeletedSlotKeepTheirPlaceAndWarnWithoutBlockingBackup) {
  TempDir tmp;
  PresetManager store(tmp.dir.getChildFile("store"));
  const auto a = store.save("Lead", preset(1));
  const auto archive = tmp.dir.getChildFile("show.zip");
  auto incomplete = preset(3);
  auto block = makeIrBlockTree("cab", 1, 200);
  block.setProperty("activeModelId", 201, nullptr);
  juce::ValueTree right("RightChainBlocks");
  right.appendChild(block, nullptr);
  incomplete.getChildWithName("ChainSnapshot").appendChild(right, nullptr);
  store.save("Broken", incomplete);
  juce::String warning;
  ASSERT_TRUE(store.exportBackup(archive, concert(a.id, "user:gone"), &warning).wasOk());
  EXPECT_TRUE(warning.contains("Broken"));
  EXPECT_TRUE(warning.contains("backup.json"));
  EXPECT_LE(warning.length(), 60);
  juce::ZipFile zip(archive);
  std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(zip.getIndexOfFileName("backup.json")));
  ASSERT_TRUE(input != nullptr);
  const auto index = juce::JSON::parse(input->readEntireStreamAsString());
  EXPECT_EQ(index["warnings"].size(), 2);
  EXPECT_TRUE(index["warnings"][0].toString().contains("Broken"));
  EXPECT_TRUE(index["warnings"][1].toString().contains("Festival at position 2"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto other = dest.save("Chorus", preset(7));
  juce::String saved;
  ASSERT_TRUE(dest.importPresets(archive, {{}, [&](const auto& next) { saved = next; return true; }}).wasOk());
  ASSERT_EQ(dest.list().size(), 3u);
  const auto lists = juce::JSON::parse(saved);
  const auto& slots = lists[0]["slots"];
  ASSERT_EQ(slots.size(), 3);
  EXPECT_EQ(slots[0]["id"].toString(), slots[2]["id"].toString());
  EXPECT_EQ(slots[1]["name"].toString(), "Chorus");
  EXPECT_NE(slots[1]["id"].toString(), other.id);
  EXPECT_FALSE(dest.load(slots[1]["id"].toString()).isValid());
}

TEST(PresetBackupTest, UnreadableSetlistSettingsStillAllowLegacyPresetTransfer) {
  TempDir tmp;
  PresetManager store(tmp.dir.getChildFile("store"));
  const auto id = store.save("Lead", preset(1)).id;
  const auto archive = tmp.dir.getChildFile("show.zip");
  juce::String warning;
  ASSERT_TRUE(store.exportBackup(archive, "[{}]", &warning).wasOk());
  EXPECT_TRUE(warning.contains("Presets only"));
  PresetManager dest(tmp.dir.getChildFile("dest"));
  EXPECT_TRUE(dest.importPresets(archive).wasOk());
  ASSERT_EQ(dest.list().size(), 1u);
  ASSERT_TRUE(store.exportBackup(archive, concert(id, id), &warning).wasOk());
  EXPECT_TRUE(warning.isEmpty());
  EXPECT_TRUE(dest.importPresets(archive).getErrorMessage().contains("read setlists"));
  EXPECT_EQ(dest.list().size(), 1u);
}

TEST(PresetBackupTest, ASecondWindowCannotRaceTheCommitOrRollBackAnotherImport) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto id = source.save("Imported", preset(3)).id;
  const auto archive = tmp.dir.getChildFile("show.zip");
  ASSERT_TRUE(source.exportBackup(archive, concert(id, id)).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto first = dest.save("A", preset(1));
  dest.save("B", preset(2));
  const auto order = dest.userPresetsDir().getChildFile("order.json");
  ASSERT_FALSE(order.exists());
  const auto result = dest.importPresets(archive, {{}, [&](const auto&) {
    std::thread second([&] {
      PresetManager other(dest.userPresetsDir());
      EXPECT_FALSE(other.move(first.id, 1));
      EXPECT_FALSE(other.rename(first.id, "Changed"));
      EXPECT_FALSE(other.remove(first.id));
      EXPECT_TRUE(other.save("A", preset(6)).id.isEmpty());
      EXPECT_TRUE(other.exportBackup(tmp.dir.getChildFile("racing.zip")).getErrorMessage().contains("busy"));
      const auto nested = other.importPresets(archive, {{}, [](const auto&) { return true; }});
      EXPECT_TRUE(nested.getErrorMessage().contains("busy"));
    });
    second.join();
    return false;
  }});
  EXPECT_TRUE(result.getErrorMessage().contains("Setlists changed"));
  EXPECT_FALSE(order.exists());
  ASSERT_EQ(dest.list().size(), 2u);
  EXPECT_TRUE(dest.rename(first.id, "Changed"));
}

TEST(PresetBackupTest, SetlistsWithoutAnyAvailableSoundsStillTravelWithoutReorderingPresets) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto archive = tmp.dir.getChildFile("last-show.zip");
  ASSERT_TRUE(source.exportBackup(archive, concert("gone", "missing")).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto existing = dest.save("Chorus", preset(9));
  juce::String sets;
  ASSERT_TRUE(dest.importPresets(archive, {{}, [&](const auto& next) { sets = next; return true; }}).wasOk());
  const auto lists = juce::JSON::parse(sets);
  EXPECT_EQ(lists[0]["slots"].size(), 3);
  EXPECT_EQ(lists[0]["slots"][1]["name"].toString(), "Chorus");
  EXPECT_NE(lists[0]["slots"][1]["id"].toString(), existing.id);
  EXPECT_FALSE(dest.userPresetsDir().getChildFile("order.json").exists());
  EXPECT_EQ(dest.list().size(), 1u);
}

TEST(PresetBackupTest, LockDoesNotPreventRecoveryOfAnObstructedPresetDirectory) {
  TempDir tmp;
  const auto dir = tmp.dir.getChildFile("Presets");
  ASSERT_TRUE(dir.replaceWithText("preserve"));
  PresetManager store(dir);
  ASSERT_TRUE(store.save("Intro", preset(1)).id.isNotEmpty());
  ASSERT_TRUE(dir.isDirectory());
  const auto siblings = tmp.dir.findChildFiles(juce::File::findFiles, false);
  ASSERT_EQ(siblings.size(), 1);
  EXPECT_EQ(siblings[0].loadFileAsString(), "preserve");
}

TEST(PresetBackupTest, ImportCompletionRefreshesTheCurrentEditor) {
  ChainTestProcessor processor;
  int oldEditor = 0, currentEditor = 0;
  processor.onPresetLibraryChanged = [&] { ++oldEditor; };
  std::thread worker([&] { processor.presetsImported(); });
  worker.join();
  processor.onPresetLibraryChanged = [&] { ++currentEditor; };
  juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
  EXPECT_EQ(oldEditor, 0);
  EXPECT_EQ(currentEditor, 1);
  processor.onPresetLibraryChanged = nullptr;
}

TEST(PresetBackupTest, ProcessorShutdownCancelsStagingAndDrainsTheWorker) {
  TempDir tmp;
  const auto archive = tmp.dir.getChildFile("cancelled.zip");
  juce::WaitableEvent started;
  bool cancelled = false;
  {
    ChainTestProcessor processor;
    processor.setPresetStoreForTesting(tmp.dir);
    auto store = processor.presetStoreForTransfer();
    ASSERT_TRUE(store.save("Intro", preset(2)).id.isNotEmpty());
    processor.queuePresetTransfer([&started, &cancelled, archive, store] {
      auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob();
      started.signal();
      const auto limit = juce::Time::getMillisecondCounterHiRes() + 5000;
      while (!job->shouldExit() && juce::Time::getMillisecondCounterHiRes() < limit)
        juce::Thread::sleep(1);
      cancelled = store.exportBackup(archive).getErrorMessage().contains("cancelled");
    });
    ASSERT_TRUE(started.wait(5000));
  }
  EXPECT_TRUE(cancelled);
  EXPECT_FALSE(archive.exists());
}

TEST(PresetBackupTest, ImportAtSetlistCapacityDoesNotAddAnySounds) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto id = source.save("Song", preset(3)).id;
  const auto archive = tmp.dir.getChildFile("show.zip");
  ASSERT_TRUE(source.exportBackup(archive, concert(id, id)).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  juce::StringArray existing;
  for (int i = 1; i <= 63; ++i)
    existing.add("{\"name\":\"Set " + juce::String(i) + "\",\"slots\":[]}");
  juce::String sets = "[" + existing.joinIntoString(",") + "]";
  const auto replace = [&](const auto& next) { sets = next; return true; };
  EXPECT_TRUE(dest.importPresets({archive, archive}, {sets, replace}).getErrorMessage().contains("64"));
  EXPECT_TRUE(dest.list().empty());
  ASSERT_TRUE(dest.importPresets(archive, {sets, replace}).wasOk());
  EXPECT_EQ(juce::JSON::parse(sets).size(), 64);
  EXPECT_TRUE(dest.importPresets(archive, {sets, replace}).getErrorMessage().contains("64"));
  EXPECT_EQ(dest.list().size(), 1u);
}

TEST(PresetBackupTest, FailedPreferenceWritesCannotOverwriteAnImportAtEditorClose) {
  TempDir tmp;
  const auto path = tmp.dir.getChildFile("prefs.settings");
  juce::PropertiesFile::Options options;
  options.millisecondsBeforeSaving = -1;
  juce::PropertiesFile destination(path, options);
  t3k::ui::UiPrefs worker(&destination);
  worker.set("existing", "original");
  {
    options.doNotSave = true;
    juce::PropertiesFile stale(path, options);
    t3k::ui::UiPrefs editor(&stale);
    int failures = 0;
    editor.onWriteFailed = [&] { ++failures; };
    editor.set("toggle", "on");
    EXPECT_FALSE(stale.needsToBeSaved());
    EXPECT_FALSE(stale.containsKey("toggle"));
    editor.remove("existing");
    EXPECT_EQ(failures, 2);
    EXPECT_FALSE(stale.needsToBeSaved());
    EXPECT_EQ(editor.get("existing"), "original");
    ASSERT_TRUE(worker.replaceIfCurrent("sets", "", "imported"));
  }
  worker.sync();
  EXPECT_EQ(worker.get("sets"), "imported");
  EXPECT_EQ(worker.get("existing"), "original");
}

TEST(PresetBackupTest, PersistentPreferencesRejectConcurrentEditsAndDeletedFiles) {
  TempDir tmp;
  const auto path = tmp.dir.getChildFile("test.settings");
  const auto name = "t3k-test-" + juce::Uuid().toString();
  juce::InterProcessLock lock(name);
  juce::PropertiesFile::Options options;
  options.millisecondsBeforeSaving = -1;
  options.processLock = &lock;
  juce::PropertiesFile file(path, options);
  t3k::ui::UiPrefs editor(&file, &lock);
  const juce::String key = "t3k.live.setlists";
  editor.set("unrelated", "keep");
  editor.set(key, "old");
  juce::String snapshot;
  juce::InterProcessLock workerLock(name);
  auto workerOptions = options;
  workerOptions.processLock = nullptr;
  juce::PropertiesFile workerFile(path, workerOptions);
  t3k::ui::UiPrefs worker(&workerFile, &workerLock);
  ASSERT_TRUE(worker.readCurrent(key, snapshot));
  ASSERT_EQ(snapshot, "old");
#if !JUCE_WINDOWS
  {
    // A different plugin format in this DAW has its own static locks.
    const t3k::StoreLock otherFormat(tmp.dir);
    ASSERT_TRUE(static_cast<bool>(otherFormat));
    const t3k::StoreLock busy(tmp.dir), notDirectory(path);
    EXPECT_FALSE(static_cast<bool>(busy));
    EXPECT_TRUE(busy.retryable());
    EXPECT_FALSE(static_cast<bool>(notDirectory));
    EXPECT_FALSE(notDirectory.retryable());
    EXPECT_FALSE(worker.replaceIfCurrent(key, snapshot, "racing edit"));
    EXPECT_EQ(worker.get(key), "old");
  }
#endif
  std::thread other([&] {
    juce::PropertiesFile second(path, options);
    t3k::ui::UiPrefs another(&second, &lock);
    another.set(key, "new");
  });
  other.join();
  EXPECT_FALSE(worker.replaceIfCurrent(key, snapshot, "import"));
  EXPECT_EQ(editor.get(key), "old");
  editor.sync();
  EXPECT_EQ(editor.get(key), "new");
  EXPECT_TRUE(worker.replaceIfCurrent(key, "new", "import"));
  editor.sync();
  EXPECT_EQ(editor.get(key), "import");
  {
    juce::PropertiesFile check(path, options);
    EXPECT_EQ(check.getValue(key), "import");
    EXPECT_EQ(check.getValue("unrelated"), "keep");
  }
  ASSERT_TRUE(path.deleteFile());
  EXPECT_FALSE(worker.readCurrent(key, snapshot));
  EXPECT_FALSE(worker.replaceIfCurrent(key, "import", "stale"));
  EXPECT_FALSE(path.exists());
  editor.set("volume", "quiet");
  EXPECT_TRUE(path.existsAsFile());
  EXPECT_TRUE(editor.get(key).isEmpty());
  EXPECT_TRUE(worker.readCurrent("volume", snapshot));
  EXPECT_EQ(snapshot, "quiet");
  EXPECT_TRUE(worker.get(key).isEmpty());
}

TEST(PresetBackupTest, SetlistConflictRestoresFilesAndOrder) {
  TempDir tmp;
  PresetManager source(tmp.dir.getChildFile("source"));
  const auto a = source.save("Lead", preset(1));
  const auto archive = tmp.dir.getChildFile("show.zip");
  ASSERT_TRUE(source.exportBackup(archive, concert(a.id, a.id)).wasOk());
  PresetManager dest(tmp.dir.getChildFile("dest"));
  const auto existing = dest.save("Previous", preset(2));
  const auto order = dest.userPresetsDir().getChildFile("order.json");
  ASSERT_TRUE(order.replaceWithText("[\"" + existing.id + "\"]"));
  const auto before = order.loadFileAsString();
  int attempts = 0;
  EXPECT_TRUE(dest.importPresets(archive).failed());
  EXPECT_TRUE(dest.importPresets(archive, {{}, [&](const juce::String&) { ++attempts; return false; }}).failed());
  EXPECT_EQ(attempts, 1);
  EXPECT_EQ(order.loadFileAsString(), before);
  ASSERT_EQ(dest.list().size(), 1u);
  EXPECT_EQ(dest.list()[0].id, existing.id);
}

TEST(PresetBackupTest, LegacyArchiveWorksButChangedPayloadAndBadPositionsFailBeforeCommit) {
  TempDir tmp;
  PresetManager store(tmp.dir.getChildFile("store"));
  const auto file = tmp.dir.getChildFile("a.t3kpreset");
  ASSERT_TRUE(t3k::presetfile::write(file, preset(1)));
  const juce::String prefix = R"({"format":"TONE3000 user preset backup","presets":["a.t3kpreset"],"version":)";
  const auto old = tmp.dir.getChildFile("old.zip");
  writeZip(old, prefix + "1}", {{"a.t3kpreset", file}});
  ASSERT_TRUE(store.importPresets(old).wasOk());
  const auto good = tmp.dir.getChildFile("good.zip");
  const auto id = store.list()[0].id;
  ASSERT_TRUE(store.exportBackup(good, concert(id, id)).wasOk());
  juce::ZipFile zip(good);
  std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(zip.getIndexOfFileName("backup.json")));
  ASSERT_TRUE(input != nullptr);
  auto index = juce::JSON::parse(input->readEntireStreamAsString());
  const auto filename = index["presets"][0].toString();
  const auto tampered = tmp.dir.getChildFile("changed.zip");
  ASSERT_TRUE(t3k::presetfile::write(file, preset(2)));
  writeZip(tampered, juce::JSON::toString(index), {{filename, file}});
  EXPECT_TRUE(store.importPresets(tampered).getErrorMessage().contains("checksum"));
  index["setlists"][0]["slots"].getArray()->set(0, 1);
  const auto bad = tmp.dir.getChildFile("bad.zip");
  const auto original = tmp.dir.getChildFile("original.t3kpreset");
  std::unique_ptr<juce::InputStream> bytes(zip.createStreamForEntry(zip.getIndexOfFileName(filename)));
  ASSERT_TRUE(bytes != nullptr);
  juce::MemoryBlock data;
  ASSERT_GT(bytes->readIntoMemoryBlock(data), 0u);
  ASSERT_TRUE(original.replaceWithData(data.getData(), data.getSize()));
  writeZip(bad, juce::JSON::toString(index), {{filename, original}});
  EXPECT_TRUE(store.importPresets({old, bad}).getErrorMessage().contains("missing preset"));

  // Malformed timing must abort both archives before writing any presets.
  index["setlists"][0]["slots"].getArray()->set(0, 0);
  int caseIndex = 0;
  for (const auto* invalid : {"[0]", "[0,1,1]", "[-2,-1,-1]", "[0,-1,86400000]", "[0,1.5,2]"}) {
    index["setlists"][0].getDynamicObject()->setProperty("cueTimesMs", juce::JSON::parse(invalid));
    const auto invalidTimes = tmp.dir.getChildFile("bad-time-" + juce::String(++caseIndex) + ".zip");
    writeZip(invalidTimes, juce::JSON::toString(index), {{filename, original}});
    EXPECT_TRUE(store.importPresets({old, invalidTimes}).getErrorMessage().contains("cue time")) << invalid;
    EXPECT_EQ(store.list().size(), 1u);
  }
  EXPECT_EQ(store.list().size(), 1u);
}

} // namespace
