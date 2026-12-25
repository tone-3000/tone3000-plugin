#include "chain_test_helpers.h"
#include "PluginFormats.h"
#include <limits>

namespace {

juce::ValueTree lv2Port(const juce::String& id, const juce::var& value) {
  return juce::ValueTree("Port", {{"id", id}, {"value", value}});
}

void expectHit(const std::vector<float>& out, int sample) {
  ASSERT_LT(static_cast<size_t>(sample), out.size());
  EXPECT_NEAR(out[sample], 0.5f, 0.001f);
  float leak = 0;
  for (int i = 0; i < static_cast<int>(out.size()); ++i) {
    if (!std::isfinite(out[i]))
      FAIL() << "non-finite sample at " << i;
    if (i != sample)
      leak = std::max(leak, std::abs(out[i]));
  }
  EXPECT_LT(leak, 0.001f);
}

void verifyPortableSlot(const juce::String& format) {
  const bool legacy = format == "VST3";
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, 48000, 512);
  proc.parameters.getParameter("gateEnabled")->setValueNotifyingHost(0.0f);
  proc.prepareToPlay(48000, 512);
  EXPECT_FALSE(proc.supportsHostedPlugins());
  EXPECT_TRUE(proc.addPlugin({}).empty());
  juce::ValueTree rig("ChainSnapshot"), left("ChainBlocks"), block("ChainBlock");
  block.setProperty("type", "insert", nullptr);
  block.setProperty("effectType", legacy ? "vst3" : "plugin", nullptr);
  if (!legacy) block.setProperty("pluginFormat", format, nullptr);
  block.setProperty("id", "example", nullptr);
  block.setProperty("pluginName", "Offline echo", nullptr);
  block.setProperty("pluginKey", "deaf-123456", nullptr);
  block.setProperty("pluginPath", "untrusted.vst3", nullptr);
  const juce::MemoryBlock bytes("settings", 8);
  block.setProperty("pluginState", juce::var(bytes), nullptr);
  block.appendChild(juce::ValueTree("LV2Controls", {}, {lv2Port("sym:gain", 0.75),
                                                      lv2Port("des:urn:example:cutoff", 0.625)}), nullptr);
  left.appendChild(block, nullptr);
  rig.appendChild(left, nullptr);
  proc.restoreFromTree(rig);
  const auto item = proc.getChainState(-1)["chain"][0];
  EXPECT_EQ(item["pluginName"].toString(), "Offline echo");
  EXPECT_EQ(item["pluginFormat"].toString(), format);
  EXPECT_EQ(item["kind"].toString(), "vst3");
  EXPECT_FALSE(static_cast<bool>(item["loaded"]));
  EXPECT_FALSE(static_cast<bool>(item["modelLoading"]));
  EXPECT_FALSE(proc.showHostedEditor("example"));
  EXPECT_TRUE(proc.setBlockParam("example", "mix", 0.6));
  std::vector<float> signal(8192);
  signal[4096] = 0.5f;
  expectHit(processStereo(proc, signal).first, 4096);
  letAudioGoIdle();
  ASSERT_FALSE(proc.duplicateChainBlock("example", "left", 1).empty());
  juce::MemoryBlock data;
  proc.getStateInformation(data);
  ASSERT_GT(data.getSize(), 4u);
  const auto state = juce::ValueTree::readFromData(static_cast<const char*>(data.getData()) + 4, data.getSize() - 4);
  const auto lane = state.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
  for (int i = 0; i < 2; ++i) {
    const auto saved = lane.getChild(i);
    EXPECT_EQ(saved["type"].toString(), "insert");
    EXPECT_EQ(saved["effectType"].toString(), legacy ? "vst3" : "plugin");
    EXPECT_EQ(saved.hasProperty("pluginFormat"), !legacy);
    if (!legacy) EXPECT_EQ(saved["pluginFormat"].toString(), format);
    EXPECT_EQ(saved["pluginKey"].toString(), "deaf-123456");
    EXPECT_FALSE(saved.hasProperty("pluginPath"));
    EXPECT_FALSE(saved.hasProperty("pluginHistory"));
    ASSERT_TRUE(saved["pluginState"].isBinaryData());
    EXPECT_TRUE(*saved["pluginState"].getBinaryData() == bytes);
    const auto controls = saved.getChildWithName("LV2Controls");
    ASSERT_EQ(controls.isValid(), format == "LV2");
    if (controls.isValid()) {
      ASSERT_EQ(controls.getNumChildren(), 2);
      const auto gain = controls.getChildWithProperty("id", "sym:gain");
      const auto cutoff = controls.getChildWithProperty("id", "des:urn:example:cutoff");
      EXPECT_DOUBLE_EQ(static_cast<double>(gain["value"]), 0.75);
      EXPECT_DOUBLE_EQ(static_cast<double>(cutoff["value"]), 0.625);
    }
    EXPECT_FLOAT_EQ(static_cast<float>(saved["mix"]), 0.6f);
  }
}

TEST(HostedPluginTest, HistorySharesSettingsButPortableCopiesAreIndependent) {
  juce::ValueTree stored("ChainBlock");
  stored.setProperty("pluginFormat", "LV2", nullptr);
  stored.setProperty("pluginKey", "deaf-123456", nullptr);
  stored.setProperty("pluginState", juce::var(juce::MemoryBlock("settings", 8)), nullptr);
  stored.appendChild(juce::ValueTree("LV2Controls", {}, {lv2Port("sym:mix", 0.25)}), nullptr);
  auto slot = HostedPlugin::read(stored);
  juce::ValueTree history("ChainBlock");
  slot->write(history, true);
  EXPECT_FALSE(history.hasProperty("pluginState"));
  EXPECT_FALSE(history.getChildWithName("LV2Controls").isValid());
  EXPECT_TRUE(slot->matchesHistory(history));
  EXPECT_FALSE(HostedPlugin::read(stored)->matchesHistory(history));
  slot.reset();
  const auto restored = HostedPlugin::read(history);
  EXPECT_TRUE(restored->matchesHistory(history));
  juce::ValueTree copy("ChainBlock");
  restored->write(copy);
  EXPECT_FALSE(copy.hasProperty("pluginHistory"));
  ASSERT_TRUE(copy["pluginState"].isBinaryData());
  EXPECT_TRUE(*copy["pluginState"].getBinaryData() == *stored["pluginState"].getBinaryData());
  EXPECT_FALSE(HostedPlugin::read(copy)->matchesHistory(history));
  auto port = copy.getChildWithName("LV2Controls").getChild(0);
  ASSERT_EQ(port["id"].toString(), "sym:mix");
  EXPECT_DOUBLE_EQ(static_cast<double>(port["value"]), 0.25);
  port.setProperty("value", 0.5, nullptr);
  restored->write(copy);
  EXPECT_EQ(copy.getNumChildren(), 1);
  const auto saved = copy.getChildWithName("LV2Controls").getChild(0);
  EXPECT_DOUBLE_EQ(static_cast<double>(saved["value"]), 0.25);
}

TEST(HostedPluginTest, MalformedLv2ControlsDoNotOverrideOpaqueState) {
  const juce::MemoryBlock bytes("settings", 8);
  juce::ValueTree stored("ChainBlock", {{"pluginFormat", "LV2"}, {"pluginKey", "deaf-123456"},
                                       {"pluginState", juce::var(bytes)}});
  juce::ValueTree controls("LV2Controls", {}, {lv2Port("sym:gain", 0.5)});
  stored.appendChild(controls, nullptr);
  const auto verify = [&] {
    juce::ValueTree copy("ChainBlock");
    HostedPlugin::read(stored)->write(copy);
    EXPECT_FALSE(copy.getChildWithName("LV2Controls").isValid());
    ASSERT_TRUE(copy["pluginState"].isBinaryData());
    EXPECT_TRUE(*copy["pluginState"].getBinaryData() == bytes);
  };
  for (const auto& port : {lv2Port("sym:gain", 0.75), lv2Port("des:other", 0.25),
                           lv2Port("sym:", 0.25), lv2Port("sym:../gain", 0.25),
                           lv2Port("sym:" + juce::String::repeatedString("x", 256), 0.25),
                           lv2Port("sym:mix", "0.5"), lv2Port("sym:mix", -0.5),
                           lv2Port("sym:mix", 1.1),
                           lv2Port("sym:mix", std::numeric_limits<double>::quiet_NaN())}) {
    controls.appendChild(port, nullptr);
    verify();
    controls.removeChild(port, nullptr);
  }
  for (int i = 0; i < 4096; ++i)
    controls.appendChild(lv2Port("sym:parameter_" + juce::String(i), 0.5), nullptr);
  verify();
}

TEST(HostedPluginTest, InvalidIdentityOrStateNeverBecomesALoadRequest) {
  juce::ValueTree block("ChainBlock");
  block.setProperty("pluginKey", "../library", nullptr);
  block.setProperty("pluginState", juce::var(juce::MemoryBlock("test", 4)), nullptr);
  auto verify = [&] {
    const auto slot = HostedPlugin::read(block);
    EXPECT_FALSE(slot->ready());
    EXPECT_FALSE(slot->recall());
    juce::ValueTree copy("ChainBlock");
    slot->write(copy);
    EXPECT_TRUE(copy["pluginKey"].toString().isEmpty());
    EXPECT_FALSE(copy.hasProperty("pluginState"));
  };
  verify();
  block.setProperty("pluginKey", "dead-beef", nullptr);
  block.setProperty("pluginState", "not binary", nullptr);
  verify();
}

TEST(HostedPluginTest, UnavailableEffectStaysDryEditableAndPortable) { verifyPortableSlot("VST3"); }

TEST(HostedPluginTest, InterruptedRecallStaysOfflineUntilExplicitRecovery) {
  juce::TemporaryFile approval(".xml");
  const auto& file = approval.getFile();
  const auto marker = file.withFileExtension("0.loading");
  int attempts = 0;
  const auto load = [&] {
    EXPECT_TRUE(marker.existsAsFile());
    return ++attempts > 1;
  };
  // An ordinary load error must not blacklist the effect.
  EXPECT_FALSE(plugin_formats::tryRecall(file, load));
  EXPECT_FALSE(marker.exists());
  EXPECT_TRUE(plugin_formats::tryRecall(file, load));
  EXPECT_FALSE(marker.exists());

  // Leaving the marker without a live owner simulates a previous crash.
  ASSERT_TRUE(marker.create().wasOk());
  EXPECT_FALSE(plugin_formats::tryRecall(file, load));
  EXPECT_EQ(attempts, 2);
  EXPECT_TRUE(marker.existsAsFile());
  EXPECT_TRUE(plugin_formats::checkRecallMarkers(file, true));
  EXPECT_FALSE(marker.exists());
  EXPECT_TRUE(plugin_formats::tryRecall(file, load));
  EXPECT_EQ(attempts, 3);
}

TEST(HostedPluginTest, OtherFormatsKeepTheirStateEvenOnAnUnsupportedPlatform) {
  for (const auto* kind : {"LV2", "AU", "LADSPA", "CLAP"}) {
    SCOPED_TRACE(kind);
    verifyPortableSlot(kind);
  }
}

TEST(HostedPluginTest, UnknownFormatsStayOfflineAndCannotSupplyPaths) {
  const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory);
  EXPECT_EQ(plugin_formats::label(dir.getChildFile("Example.VST3")), "VST3");
  EXPECT_EQ(plugin_formats::label(dir.getChildFile("Test.component")), "AU");
  EXPECT_EQ(plugin_formats::label(dir.getChildFile("Test.lv2")), "LV2");
  EXPECT_EQ(plugin_formats::label(dir.getChildFile("Test.so")), "LADSPA");
  EXPECT_FALSE(plugin_formats::selectable(dir.getChildFile("TONE3000.lv2")));
  EXPECT_FALSE(plugin_formats::selectable(dir.getChildFile("effect.zip")));
  juce::ValueTree data("ChainBlock");
  data.setProperty("pluginKey", "deaf-123456", nullptr);
  data.setProperty("pluginFormat", "CLAP", nullptr);
  EXPECT_FALSE(plugin_formats::supported("CLAP"));
  EXPECT_FALSE(HostedPlugin::read(data)->recall());
  for (const auto* kind : {"", "../VST3", "drive:AU", "folder\\LV2",
                           "123456789012345678901234567890123"}) {
    data.setProperty("pluginFormat", kind, nullptr);
    juce::ValueTree result("ChainBlock");
    HostedPlugin::read(data)->write(result);
    EXPECT_TRUE(result["pluginKey"].toString().isEmpty());
  }
}

}  // namespace
