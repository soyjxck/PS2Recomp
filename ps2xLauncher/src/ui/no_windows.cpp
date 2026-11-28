// Built without the debug windows' libraries (PS2X_ENABLE_DEBUG_UI=OFF) there
// is no setup window and no launcher: --install does the setup's work from the
// command line, and the game starts at once.
#include "ui/ui.h"

namespace ps2x::launcher
{
    int runFrontEnd(const std::filesystem::path &, FirstPage)
    {
        return -1;
    }
}
