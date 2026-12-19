#include "RigLibrary.h"

#include <juce_cryptography/juce_cryptography.h>
#include <map>
#include <cstring>

namespace t3k::ui {

namespace library {

static juce::File copyPath(const juce::File& dir, const rigs::Recipe& recipe) {
  const auto hash = juce::SHA256(recipe.text.toRawUTF8(), recipe.text.getNumBytesAsUTF8());
  return dir.getChildFile(hash.toHexString() + ".t3krig");
}

juce::Result read(const juce::URL& file, rigs::Recipe& recipe) {
  if (!file.isLocalFile() || !file.getFileName().endsWithIgnoreCase(".t3krig"))
    return juce::Result::fail("Choose a local .t3krig file.");
  auto input = file.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress));
  if (!input) return juce::Result::fail("Could not open the rig file.");
  juce::MemoryBlock data;
  input->readIntoMemoryBlock(data, rigs::maxBytes + 1);
  const auto* bytes = static_cast<const char*>(data.getData());
  const int count = static_cast<int>(data.getSize());
  if (count < 1 || count > rigs::maxBytes || std::memchr(bytes, 0, data.getSize()) ||
      !juce::CharPointer_UTF8::isValidString(bytes, count))
    return juce::Result::fail("Choose a UTF-8 recipe under 32 KB.");
  return rigs::parse(juce::String::fromUTF8(bytes, count), recipe);
}

juce::Result keep(const juce::File& dir, const rigs::Recipe& recipe) {
  if (dir == juce::File() || dir.createDirectory().failed())
    return juce::Result::fail("Could not create the rig library.");
  const auto file = copyPath(dir, recipe);
  if (file.exists()) {
    rigs::Recipe existing;
    if (read(juce::URL(file), existing).wasOk() && existing.text == recipe.text)
      return juce::Result::ok();
    return juce::Result::fail("Could not add this copy to the library.");
  }
  return file.replaceWithData(recipe.text.toRawUTF8(), recipe.text.getNumBytesAsUTF8())
             ? juce::Result::ok() : juce::Result::fail("Could not write the rig file.");
}

juce::Result forget(const juce::File& dir, const rigs::Recipe& recipe) {
  if (dir != juce::File()) {
    const auto file = copyPath(dir, recipe);
    rigs::Recipe existing;
    if (read(juce::URL(file), existing).wasOk() && existing.text == recipe.text && file.deleteFile())
      return juce::Result::ok();
  }
  return juce::Result::fail("The library copy changed. Reopen Community Rigs.");
}

Shelf scan(const juce::File& dir) {
  Shelf shelf;
  if (!dir.isDirectory()) return shelf;
  std::multimap<juce::int64, juce::File, std::greater<>> files;
  for (const auto& file : dir.findChildFiles(juce::File::findFiles, false, "*.t3krig"))
    files.emplace(file.getLastModificationTime().toMilliseconds(), file);
  for (const auto& entry : files) {
    const auto& file = entry.second;
    rigs::Recipe recipe;
    if (!file.isSymbolicLink() && read(juce::URL(file), recipe).wasOk() && copyPath(dir, recipe) == file)
      shelf.push_back(std::move(recipe));
  }
  return shelf;
}

juce::Result capture(Backend& backend, const rigs::Credits& credits, rigs::Recipe& recipe) {
  std::vector<float> values;
  for (const auto& id : rigs::parameterIds()) {
    const auto* p = backend.parameter(id);
    if (!p) return juce::Result::fail("Could not capture the rig controls.");
    values.push_back(p->getValue());
  }
  return rigs::encode(credits, backend.sharedRigSnapshot(), values, recipe);
}

}  // namespace library

void RigResolver::cancel() {
  request_.reset();
  scope_.reset();
  ready_ = {};
  tones_.clear();
  recipe_ = {};
}

void RigResolver::start(const rigs::Recipe& recipe, Backend::RigReady ready) {
  cancel();
  request_ = std::make_shared<rigs::Request>();
  recipe_ = recipe;
  ready_ = std::move(ready);
  next();
}

void RigResolver::fail(const juce::String& reason) {
  auto ready = std::move(ready_);
  cancel();
  ready(reason, {});
}

void RigResolver::next() {
  if (!recipe_.blocks.empty()) {
    if (!session_.authenticated()) return fail("Sign in to TONE3000 to download models.");
    if (!session_.online()) return fail("Connect to the internet to download models.");
  }

  if (tones_.size() == recipe_.blocks.size()) {
    auto prepare = scope_.wrap([this](const juce::String& error) {
      if (error.isNotEmpty()) return fail("Sign in again to download models.");
      std::vector<juce::String> catalog;
      for (const auto& tone : tones_) catalog.push_back(tone.toJson());
      backend_.prepareSharedRig(recipe_.text, catalog, request_, scope_.wrap(std::move(ready_)));
    });
    if (tones_.empty()) prepare(juce::String());
    else session_.ensureNativeAuth(std::move(prepare));
    return;
  }

  const auto& block = recipe_.blocks[tones_.size()];
  const int id = block["toneId"];
  const int modelId = block["activeModelId"];
  const auto format = block["type"].toString();
  session_.getTone(id, scope_.wrap([this, id, modelId, format](Result<Tone> tone) {
    if (!tone || tone->id != id || !tone->format.equalsIgnoreCase(format) ||
        !bool(tone->raw.getProperty("is_public", true)))
      return fail("Tone " + juce::String(id) + " is unavailable or incompatible.");
    session_.listToneModels(id, format, scope_.wrap([this, id, modelId, tone](Result<std::vector<Model>> models) {
      if (models) {
        for (const auto& model : *models) {
          if (model.id != modelId || int(model.raw.getProperty("tone_id", id)) != id || model.modelUrl.isEmpty())
            continue;
          tones_.push_back(tone->withModels({model}));
          return next();
        }
      }
      fail("Model " + juce::String(modelId) + " is missing or unsupported.");
    }));
  }));
}

}  // namespace t3k::ui
