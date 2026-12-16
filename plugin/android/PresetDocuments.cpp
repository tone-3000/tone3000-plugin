#include "PresetDocuments.h"

namespace t3k {
namespace {

struct PresetDocuments final : juce::JNIClassBase {
  PresetDocuments() : JNIClassBase("com/TONE3000/TONE3000/PresetDocuments", 0, nullptr, 0) {}

  void initialiseFields(JNIEnv* env) override {
    if (getJclass() != nullptr)
      exportBackup = resolveStaticMethod(env, "exportBackup",
          "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)Z");
  }

  jmethodID exportBackup = nullptr;
};

PresetDocuments documents;

}  // namespace

bool exportPresetDocument(const juce::File& source, const juce::URL& destination) {
  if (documents.exportBackup == nullptr) return false;
  auto* env = juce::getEnv();
  const auto saved = env->CallStaticBooleanMethod(documents.getJclass(), documents.exportBackup,
      juce::getAppContext().get(), juce::javaString(source.getFullPathName()).get(),
      juce::javaString(destination.toString(true)).get());
  return !juce::jniCheckHasExceptionOccurredAndClear() && saved != 0;
}

}  // namespace t3k
