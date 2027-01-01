// The version service decides what to offer. Only a standalone application
// can supply a downloader, and only a verified package can launch setup.
#pragma once

#include <juce_core/juce_core.h>
#include <atomic>
#include <functional>
#include <memory>

namespace t3k::ui {

struct UpdateInstaller {
  virtual ~UpdateInstaller() = default;
  virtual bool launch(bool automatic) = 0;

  // Runs on the download worker. A null result means no package was trusted.
  using Download = std::function<std::shared_ptr<UpdateInstaller>(const juce::String&, const std::atomic<bool>&)>;
  static Download standalone();
};

}  // namespace t3k::ui
