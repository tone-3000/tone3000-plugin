// The Windows standalone's inline host for a VST3 editor (see PluginView in
// Backend.h). The vendor editor is a native child window, so the host puts
// it in a window of its own whose region follows what the card shows:
// clipped by the scrolling column and cut around popovers, toasts and
// dialogs drawn above it. Editors with content-scale support follow the UI
// zoom and shrink to fit the card. Fixed editors keep their size and scroll.
#pragma once

#include <memory>
#include <string>

#include "Backend.h"

class TONE3000Processor;

namespace t3k::ui {

// Null where the processor cannot host effects.
std::unique_ptr<PluginView> makeHostedPluginView(TONE3000Processor& processor, const std::string& blockId);

}  // namespace t3k::ui
