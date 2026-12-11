#include "ToneIdentity.h"
#include "ImageLoader.h"

namespace t3k::ui {

namespace {
// The hash of the file a local block is playing; "" for a catalog block and
// for a file that has none.
juce::String playingContentHash(const ChainItem& block) {
  if (!block.isTone() || !block.tone.local) return {};
  for (const auto& model : block.tone.models)
    if (model.id == block.activeModelId) return model.contentHash;
  return {};
}
}  // namespace

ToneIdentity::ToneIdentity(ChainStore& chain, ToneSession& session) : chain_(chain), session_(session) {
  chain_.addListener(this);
  session_.addListener(this);
  resolve();
}

ToneIdentity::~ToneIdentity() {
  session_.removeListener(this);
  chain_.removeListener(this);
}

const Tone* ToneIdentity::find(const ChainItem& block) const {
  const auto hash = playingContentHash(block);
  if (hash.isEmpty()) return nullptr;
  const auto answer = answers_.find(hash);
  return answer != answers_.end() && answer->second.tone ? &*answer->second.tone : nullptr;
}

ChainItem ToneIdentity::shown(const ChainItem& block) const {
  ChainItem item = block;
  const Tone* tone = find(block);
  if (tone == nullptr) return item;
  auto& shown = item.tone;
  shown.id = tone->id;
  shown.title = tone->title;
  if (tone->gear.isNotEmpty()) shown.gear = tone->gear;  // else the gear native read off the file
  // Keep the user's folder.png when the local model matches a catalog tone.
  if (!shown.image.startsWith(ImageLoader::kEmbeddedPngPrefix))
    shown.image = tone->images.empty() ? juce::String() : tone->images.front();
  shown.user = tone->user ? std::optional<ToneUserRef>(ToneUserRef{tone->user->username, tone->user->avatarUrl})
                          : std::nullopt;
  shown.publishedAt = tone->publishedAt;
  shown.modelsCount = tone->modelsCount;
  shown.a2ModelsCount = tone->a2ModelsCount;
  shown.downloadsCount = tone->downloadsCount;
  shown.favoritesCount = tone->favoritesCount;
  shown.isFavorite = tone->isFavorite;
  shown.url = tone->url;
  return item;
}

void ToneIdentity::refresh(const Tone& tone) {
  bool changed = false;
  for (auto& [hash, answer] : answers_) {
    if (!answer.tone || answer.tone->id != tone.id) continue;
    changed = changed || juce::JSON::toString(answer.tone->raw, true) != juce::JSON::toString(tone.raw, true);
    answer.tone = tone;
  }
  if (changed) announce();
}

void ToneIdentity::chainChanged(const ChainState&) { resolve(); }

void ToneIdentity::sessionChanged() {
  if (session_.authenticated()) {
    resolve();
    return;
  }
  scope_.reset();
  packs_.clear();
  if (answers_.empty()) return;
  answers_.clear();
  announce();
}

void ToneIdentity::resolve() {
  if (!session_.authenticated()) return;
  for (const auto* block : chain_.state().toneBlocks()) {
    const auto hash = playingContentHash(*block);
    if (hash.isEmpty()) continue;
    const auto answer = answers_.find(hash);
    const bool unasked = answer == answers_.end();
    const bool stale = !unasked && answer->second.state == Answer::State::failed &&
                       now() - answer->second.failedAtMs >= kRetryMs;
    if (unasked || stale) ask(hash);
  }
}

void ToneIdentity::ask(const juce::String& contentHash) {
  answers_[contentHash] = {};
  session_.findToneByContent(contentHash, scope_.wrap([this, contentHash](Result<std::optional<Tone>> found) {
    auto& answer = answers_[contentHash];
    // Its pack answered first: the file stays with the tone it was loaded beside.
    if (answer.tone) return;
    if (!found) {
      // Quiet by design: the block simply stays the file it is.
      juce::Logger::writeToLog("Tone lookup skipped: " + found.error);
      answer.state = Answer::State::failed;
      answer.failedAtMs = now();
      return;
    }
    answer.state = Answer::State::known;
    answer.tone = *found;
    if (!answer.tone) return;
    const Tone tone = *answer.tone;  // learnPack may grow the map under `answer`
    announce();
    learnPack(tone);
  }));
}

void ToneIdentity::learnPack(const Tone& tone) {
  if (!packs_.insert(tone.id).second) return;
  session_.listToneModels(tone.id, tone.format, scope_.wrap([this, tone](Result<std::vector<Model>> models) {
    if (!models) {
      // The pack's other files are asked about one by one instead.
      juce::Logger::writeToLog("Tone pack lookup skipped: " + models.error);
      packs_.erase(tone.id);
      return;
    }
    std::set<juce::String> learned;
    for (const auto& model : *models) {
      const auto hash = model.raw["content_hash"].toString();
      if (hash.isEmpty()) continue;
      auto& answer = answers_[hash];
      if (answer.state == Answer::State::known) continue;  // an answer of its own stands
      answer.state = Answer::State::known;
      answer.tone = tone;
      learned.insert(hash);
    }
    if (playing(learned)) announce();
  }));
}

bool ToneIdentity::playing(const std::set<juce::String>& contentHashes) const {
  for (const auto* block : chain_.state().toneBlocks())
    if (contentHashes.count(playingContentHash(*block)) > 0) return true;
  return false;
}

void ToneIdentity::announce() {
  listeners_.call([](Listener& l) { l.toneIdentityChanged(); });
}

}  // namespace t3k::ui
