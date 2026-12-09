#include "AudioSearch.h"

namespace t3k::ui {

namespace {
juce::var names(const std::vector<juce::String>& values) {
  juce::Array<juce::var> out;
  for (const auto& v : values) out.add(v);
  return out;
}
}  // namespace

juce::String AudioSearch::requestBody(const juce::var& embedding, const ToneQuery& query) {
  auto* body = new juce::DynamicObject();
  const juce::var owner(body);
  body->setProperty("embedding", embedding);
  body->setProperty("limit", kResults);
  body->setProperty("min_trending_score", kMinTrendingScore);
  if (query.gear.isNotEmpty() && offersGear(query.gear)) body->setProperty("gear", names({query.gear}));
  if (!query.tags.empty()) body->setProperty("tags", names(query.tags));
  if (!query.makes.empty()) body->setProperty("makes", names(query.makes));
  if (!query.creators.empty()) body->setProperty("creators", names(query.creators));
  if (query.verified) body->setProperty("verified", true);
  return juce::JSON::toString(owner, true);
}

}  // namespace t3k::ui
