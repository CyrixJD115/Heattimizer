#include "proxy/dxgi_proxy.h"

#include <stdio.h>
#include <string.h>

#include "core/build_info.h"
#include "core/log.h"
#include "core/util.h"

extern "C" HRESULT WINAPI ht_proxy_stub_missing()
{
    // E_NOTIMPL: the only honest answer an export can give when the system's
    // dxgi.dll turns out not to have it. Nothing that works on vanilla can ever
    // end up here, because a call to a missing export would not have linked.
    return E_NOTIMPL;
}

// Defines the pointer slot and the exported thunk for one name:
//
//     SomeExport:  jmp *ht_orig_SomeExport(%rip)     ; 6 bytes, nothing else
//
// The slots were declared with C linkage by the header, which is what the inline
// assembly refers to.
#define HT_DEFINE_EXPORT(name)                                              \
    void* ht_orig_##name = reinterpret_cast<void*>(&ht_proxy_stub_missing); \
    extern "C" __declspec(dllexport) __declspec(naked) void name()          \
    {                                                                       \
        __asm__ __volatile__("jmp *ht_orig_" #name "(%rip)");               \
    }
HT_DXGI_EXPORTS(HT_DEFINE_EXPORT)
#undef HT_DEFINE_EXPORT

namespace ht::proxy {

namespace {

constexpr wchar_t kRealName[] = L"dxgi.dll";

struct ExportEntry {
    const char* name;
    void** slot;
};

#define HT_ENTRY(name) {#name, &ht_orig_##name},
ExportEntry kExports[] = {HT_DXGI_EXPORTS(HT_ENTRY)};
#undef HT_ENTRY

wchar_t g_realPath[util::kPathCch] = {};
HMODULE g_real = nullptr;
char g_failure[512] = {};

bool Fail(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(g_failure, sizeof g_failure, format, args);
    va_end(args);
    return false;
}

}  // namespace

bool LoadReal()
{
    g_failure[0] = 0;
    g_realPath[0] = 0;
    g_real = nullptr;

    // Always by absolute path: with a bare name the loader would find this
    // proxy again, because it sits in the application directory.
    if (!util::SystemDllPath(kRealName, g_realPath, util::kPathCch)) {
        return Fail("cannot build the path of the system dxgi.dll");
    }
    g_real = LoadLibraryW(g_realPath);
    if (!g_real) {
        const DWORD error = GetLastError();
        g_realPath[0] = 0;
        return Fail("LoadLibrary of the system dxgi.dll failed (error %lu)", error);
    }
    for (ExportEntry& entry : kExports) {
        if (FARPROC proc = GetProcAddress(g_real, entry.name)) {
            *entry.slot = reinterpret_cast<void*>(proc);
        }
    }
    return true;
}

const wchar_t* RealDllPath()
{
    return g_realPath;
}

const char* FailureReason()
{
    return g_failure;
}

void Report()
{
    char path8[util::kPathCch * 4];
    util::ToUtf8(g_realPath, path8, sizeof path8);

    uint32_t version[4] = {};
    if (build::ReadFileVersion(g_realPath, version)) {
        log::Info("proxy           : system dxgi.dll %u.%u.%u.%u at %s", version[0], version[1],
            version[2], version[3], path8);
    } else {
        log::Info("proxy           : system dxgi.dll (no version resource) at %s", path8);
    }

    const size_t total = sizeof kExports / sizeof kExports[0];
    size_t resolved = 0;
    char stubbed[1024] = {};
    for (const ExportEntry& entry : kExports) {
        if (*entry.slot != reinterpret_cast<void*>(&ht_proxy_stub_missing)) {
            ++resolved;
            continue;
        }
        if (stubbed[0] != 0) {
            strncat(stubbed, " ", sizeof stubbed - strlen(stubbed) - 1);
        }
        strncat(stubbed, entry.name, sizeof stubbed - strlen(stubbed) - 1);
    }
    log::Info("proxy           : %u exports, %u bound to the system DLL, %u stubbed "
              "(absent here, return E_NOTIMPL): %s",
        static_cast<unsigned>(total), static_cast<unsigned>(resolved),
        static_cast<unsigned>(total - resolved), stubbed);
}

}  // namespace ht::proxy
