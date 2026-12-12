// dxgi.dll proxy: every export of the system DLL is re-exported here as a bare
// jump through a pointer, so callers reach the real implementation with their
// arguments, stack and return value untouched.
#pragma once
#include <cstddef>
#include <windows.h>

#include "proxy/dxgi_exports.h"

// Called by an export the host's real dxgi.dll does not provide.
extern "C" HRESULT WINAPI ht_proxy_stub_missing();

// One pointer per export. Holds ht_proxy_stub_missing until bound to the real
// function, so a call can never jump through null - not even while the DLL that
// will provide the real function is still loading.
#define HT_DECLARE_SLOT(name) extern "C" void* ht_orig_##name;
HT_DXGI_EXPORTS(HT_DECLARE_SLOT)
#undef HT_DECLARE_SLOT

namespace ht::proxy {

// Loads the real system dxgi.dll by absolute path and binds every export.
// Runs inside DllMain, so it touches nothing but the loader. When it returns
// false the DLL must refuse to load (the game then starts without a proxy).
bool LoadReal();

// Path of the system dxgi.dll that was loaded (empty before LoadReal).
const wchar_t* RealDllPath();

// Best-effort one-line record of a LoadReal() failure, for the log.
const char* FailureReason();

// Logs where the exports point and which ones are stubbed.
void Report();

}  // namespace ht::proxy
