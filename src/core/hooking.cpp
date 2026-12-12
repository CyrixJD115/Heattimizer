#include "core/hooking.h"

#include <MinHook.h>

#include "core/log.h"

namespace ht::hooking {

namespace {
bool g_ready = false;
}

bool Initialize()
{
    if (g_ready) {
        return true;
    }
    const MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        log::Error("minhook         : MH_Initialize failed: %s", MH_StatusToString(status));
        return false;
    }
    g_ready = true;
    log::Info("minhook         : %s initialised (idle) - no hooks created",
        HEATTIMIZER_MINHOOK_VERSION);
    return true;
}

void Shutdown()
{
    if (!g_ready) {
        return;
    }
    g_ready = false;
    MH_Uninitialize();
}

}  // namespace ht::hooking
