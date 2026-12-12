// MinHook lifecycle.
//
// M1: the library is linked and initialised but idle - no hook is ever created
// and no game memory is read, written or patched.
#pragma once

namespace ht::hooking {

// Initialises the hook library. Idempotent; logs the outcome. Returns false
// when hooking is unavailable, in which case callers must run vanilla.
bool Initialize();

// Tears the hook library down. Only for a real DLL unload: never called while
// the process is exiting, where the OS reclaims everything anyway and doing
// work under the loader lock is only a risk.
void Shutdown();

}  // namespace ht::hooking
