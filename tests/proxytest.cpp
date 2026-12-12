// ht_proxytest.exe - a stand-in for the game.
//
// Like NeedForSpeedHeat.exe it imports nothing from dxgi.dll itself: it links
// d3d11.dll, and dxgi.dll arrives through d3d11's import table. Every line it
// prints starts with "RESULT ", so tests/run_wine_tests.sh can diff a run with
// the proxy against a run without it: the proxy is correct when the two are
// identical and the only difference is which dxgi.dll got loaded.
//
//   ht_proxytest.exe
//   ht_proxytest.exe --call-stub <export>   (calls one export with no arguments)
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>

#include "core/util.h"
#include "proxy/dxgi_exports.h"

namespace {

constexpr wchar_t kExeName[] = L"NeedForSpeedHeat.exe";

struct Module {
    wchar_t path[1024];
};

Module g_dxgiModules[4];
int g_dxgiModuleCount = 0;
wchar_t g_exeDir[1024] = {};

void FindDxgiModules()
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }
    MODULEENTRY32W entry = {};
    entry.dwSize = sizeof entry;
    for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szModule, L"dxgi.dll") == 0 && g_dxgiModuleCount < 4) {
            wcscpy(g_dxgiModules[g_dxgiModuleCount].path, entry.szExePath);
            ++g_dxgiModuleCount;
        }
    }
    CloseHandle(snapshot);
}

// The dxgi.dll that sits in the exe's own directory: the proxy, if there is one.
HMODULE ProxyModule()
{
    for (int i = 0; i < g_dxgiModuleCount; ++i) {
        if (_wcsnicmp(g_dxgiModules[i].path, g_exeDir, wcslen(g_exeDir)) == 0) {
            return GetModuleHandleW(g_dxgiModules[i].path);
        }
    }
    return nullptr;
}

template <typename Fn>
Fn Export(HMODULE module, const char* name)
{
    FARPROC proc = GetProcAddress(module, name);
    return proc ? reinterpret_cast<Fn>(reinterpret_cast<void*>(proc)) : nullptr;
}

}  // namespace

int main(int argc, char** argv)
{
    wchar_t exe[1024] = {};
    GetModuleFileNameW(nullptr, exe, 1024);
    wchar_t* lastSlash = wcsrchr(exe, L'\\');
    if (lastSlash) {
        wcsncpy(g_exeDir, exe, static_cast<size_t>(lastSlash - exe) + 1);
        g_exeDir[lastSlash - exe + 1] = 0;
    }

    FindDxgiModules();
    HMODULE proxy = ProxyModule();
    HMODULE dxgi = proxy ? proxy : (g_dxgiModuleCount ? GetModuleHandleW(g_dxgiModules[0].path) : nullptr);

    printf("RESULT exe=%s\n", ht::util::Utf8<4096>(exe).bytes);
    printf("RESULT process_is_game=%d\n", _wcsicmp(lastSlash ? lastSlash + 1 : exe, kExeName) == 0);
    for (int i = 0; i < g_dxgiModuleCount; ++i) {
        printf("RESULT dxgi_module_%d=%s\n", i, ht::util::Utf8<4096>(g_dxgiModules[i].path).bytes);
    }
    printf("RESULT proxy_loaded=%d\n", proxy ? 1 : 0);
    printf("RESULT dxgi_available=%d\n", dxgi ? 1 : 0);
    if (!dxgi) {
        return 3;
    }

    int missing = 0;
#define HT_FIND_EXPORT(name) if (!GetProcAddress(dxgi, #name)) ++missing;
    HT_DXGI_EXPORTS(HT_FIND_EXPORT)
#undef HT_FIND_EXPORT
    printf("RESULT exports_missing=%d\n", missing);

    if (argc == 3 && strcmp(argv[1], "--call-stub") == 0) {
        const auto stub = Export<HRESULT (WINAPI*)()>(dxgi, argv[2]);
        const HRESULT hr = stub ? stub() : E_FAIL;
        printf("RESULT stub_hr=0x%08lx\n", static_cast<unsigned long>(hr));
        return stub ? 0 : 4;
    }

    // d3d11.dll is imported by this executable, so it is already loaded with
    // its dxgi.dll imports bound (to the proxy when one is present).
    const auto createFactory1 = Export<HRESULT (WINAPI*)(REFIID, void**)>(dxgi, "CreateDXGIFactory1");
    IDXGIFactory1* factory = nullptr;
    HRESULT hr = createFactory1 ? createFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(&factory))
                                : E_FAIL;
    printf("RESULT factory1_hr=0x%08lx\n", static_cast<unsigned long>(hr));

    IDXGIAdapter1* adapter = nullptr;
    hr = factory ? factory->EnumAdapters1(0, &adapter) : E_FAIL;
    printf("RESULT enum_adapters_hr=0x%08lx\n", static_cast<unsigned long>(hr));
    if (adapter) {
        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        printf("RESULT adapter=%s vendor=0x%04x device=0x%04x\n", ht::util::Utf8<4096>(desc.Description).bytes,
            desc.VendorId, desc.DeviceId);
    }

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_1_0_CORE;
    hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
    printf("RESULT d3d11_hr=0x%08lx feature_level=0x%x\n", static_cast<unsigned long>(hr), level);

    if (context) {
        context->Release();
    }
    if (device) {
        device->Release();
    }
    if (adapter) {
        adapter->Release();
    }
    if (factory) {
        factory->Release();
    }
    // The proxy writes Heattimizer.log from its own thread. Give it a moment
    // so the log is complete when this short-lived process exits.
    if (proxy) {
        Sleep(1500);
    }
    return 0;
}
