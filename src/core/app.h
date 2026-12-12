// Startup orchestration. Everything that is not needed for forwarding runs on a
// worker thread, after DllMain has returned and the loader lock is gone.
#pragma once
#include <windows.h>

namespace ht::app {

// Called from DllMain(DLL_PROCESS_ATTACH), once proxy::LoadReal() has succeeded.
void OnProcessAttach(HINSTANCE selfModule);

// Called from DllMain(DLL_PROCESS_DETACH). `terminating` is true when the whole
// process is exiting, as opposed to the DLL being unloaded on its own.
void OnProcessDetach(bool terminating);

}  // namespace ht::app
