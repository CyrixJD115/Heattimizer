// Entry point of dxgi.dll (Heattimizer).
//
// DllMain does exactly two things: bind the forwarded exports to the real
// system dxgi.dll, and start the worker thread. Nothing else belongs under the
// loader lock.
#include <windows.h>

#include "core/app.h"
#include "core/log.h"
#include "core/util.h"
#include "proxy/dxgi_proxy.h"

namespace {

// Last resort when forwarding is impossible. The loader is about to reject this
// DLL, so leave the reason next to the exe.
void LogFatalStartupFailure()
{
    wchar_t exePath[ht::util::kPathCch] = {};
    wchar_t exeDir[ht::util::kPathCch] = {};
    wchar_t logPath[ht::util::kPathCch] = {};
    if (!ht::util::ExePath(exePath, ht::util::kPathCch)
        || !ht::util::DirName(exePath, exeDir, ht::util::kPathCch)
        || !ht::util::JoinPath(exeDir, L"Heattimizer.log", logPath, ht::util::kPathCch)) {
        return;
    }
    if (ht::log::OpenAppend(logPath)) {
        ht::log::Error("FATAL: cannot forward to the system dxgi.dll (%s). Remove dxgi.dll from "
                   "the game folder to run vanilla.", ht::proxy::FailureReason());
        ht::log::Close();
    }
}

}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(instance);
        if (!ht::proxy::LoadReal()) {
            LogFatalStartupFailure();
            return FALSE;
        }
        ht::app::OnProcessAttach(instance);
        break;
    case DLL_PROCESS_DETACH:
        ht::app::OnProcessDetach(reserved != nullptr);
        break;
    default:
        break;
    }
    return TRUE;
}
