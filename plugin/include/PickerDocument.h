#pragma once

#include <juce_core/juce_core.h>

namespace t3k::picker {

// Keep the picker's access grant. A content provider can report a local
// path that scoped storage does not let the app open.
inline std::unique_ptr<juce::InputStream> open(const juce::URL& url) {
#if JUCE_ANDROID
  if (url.getScheme() == "content") {
    const auto document = juce::AndroidDocument::fromDocument(url);
    if (juce::jniCheckHasExceptionOccurredAndClear() || !document) return nullptr;
    // JUCE 9.0.7 handles read exceptions but a revoked grant or a file
    // deleted between selection and open can still leave one pending.
    auto input = document.createInputStream();
    if (juce::jniCheckHasExceptionOccurredAndClear()) return nullptr;
    return input;
  }
#endif
  return url.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress));
}

}  // namespace t3k::picker
