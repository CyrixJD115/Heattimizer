// Small Win32 helpers shared by every Heattimizer module.
#pragma once
#include <cstddef>
#include <cstdint>
#include <windows.h>

namespace ht::util {

// Capacity for path buffers. Wine paths below "Z:\" get long; MAX_PATH is not enough.
constexpr size_t kPathCch = 1024;

// Full path of the main executable.
bool ExePath(wchar_t* out, size_t cch);

// Directory part of `path`, including the trailing separator.
bool DirName(const wchar_t* path, wchar_t* out, size_t cch);

// Final path component. Points into `path`.
const wchar_t* BaseName(const wchar_t* path);

// "<dir>\<name>". `dir` may or may not end with a separator, and `out` may alias `dir`.
bool JoinPath(const wchar_t* dir, const wchar_t* name, wchar_t* out, size_t cch);

bool EqualsI(const wchar_t* a, const wchar_t* b);
bool IsDigits(const wchar_t* text);

// Absolute path of `dllName` inside the Windows system directory. Always load
// system DLLs this way: a bare name would resolve to the proxy itself.
bool SystemDllPath(const wchar_t* dllName, wchar_t* out, size_t cch);

bool ReadEnv(const wchar_t* name, wchar_t* out, size_t cch);

// True when the variable is set to 1 / true / yes / on (case-insensitive).
bool EnvFlag(const wchar_t* name);

// UTF-8 copy of a wide string, for the log. Always NUL-terminates.
void ToUtf8(const wchar_t* in, char* out, size_t capacity);

// A wide string converted to UTF-8 for the log. printf's %ls converts through
// the ANSI code page (a Latin-1 byte for "e-acute", not UTF-8), so it is never
// used: everything non-ASCII reaches the log through this helper.
template <size_t kBytes = 1024>
struct Utf8 {
    char bytes[kBytes];
    explicit Utf8(const wchar_t* text) { ToUtf8(text, bytes, kBytes); }
};

// Process-heap memory that frees itself. `data` is null when allocation failed.
struct HeapMemory {
    void* data;
    explicit HeapMemory(size_t size) : data(HeapAlloc(GetProcessHeap(), 0, size)) {}
    ~HeapMemory()
    {
        if (data) {
            HeapFree(GetProcessHeap(), 0, data);
        }
    }
    HeapMemory(const HeapMemory&) = delete;
    HeapMemory& operator=(const HeapMemory&) = delete;
};

// Resolves a procedure from an already loaded module, or nullptr when absent.
template <typename Fn>
Fn Proc(HMODULE module, const char* name)
{
    FARPROC proc = ::GetProcAddress(module, name);
    return proc ? reinterpret_cast<Fn>(reinterpret_cast<void*>(proc)) : nullptr;
}

}  // namespace ht::util
