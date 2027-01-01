#include "StandaloneStateAutosave.h"

namespace StandaloneStateAutosave {

// Nothing to do on Windows and Linux: the standalone app saves its state on
// window close there (StandaloneFilterWindow::closeButtonPressed).
void install() {}

}  // namespace StandaloneStateAutosave
