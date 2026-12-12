#include "core/util.h"

#include <string.h>
#include <wchar.h>

namespace ht::util {

bool ExePath(wchar_t* out, size_t cch)
{
    out[0] = 0;
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetModuleFileNameW(nullptr, out, static_cast<DWORD>(cch));
    return length > 0 && length < cch && GetLastError() != ERROR_INSUFFICIENT_BUFFER;
}

bool DirName(const wchar_t* path, wchar_t* out, size_t cch)
{
    size_t length = wcslen(path);
    while (length > 0 && path[length - 1] != L'\\' && path[length - 1] != L'/') {
        --length;
    }
    if (length == 0 || length >= cch) {
        out[0] = 0;
        return false;
    }
    wmemcpy(out, path, length);
    out[length] = 0;
    return true;
}

const wchar_t* BaseName(const wchar_t* path)
{
    const wchar_t* base = path;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') {
            base = p + 1;
        }
    }
    return base;
}

bool JoinPath(const wchar_t* dir, const wchar_t* name, wchar_t* out, size_t cch)
{
    const size_t dirLength = wcslen(dir);
    const size_t nameLength = wcslen(name);
    const bool needsSeparator =
        dirLength > 0 && dir[dirLength - 1] != L'\\' && dir[dirLength - 1] != L'/';
    const size_t total = dirLength + (needsSeparator ? 1 : 0) + nameLength;
    if (total >= cch) {
        if (out != dir && cch > 0) {
            out[0] = 0;
        }
        return false;
    }
    if (out != dir) {
        wmemcpy(out, dir, dirLength);
    }
    size_t at = dirLength;
    if (needsSeparator) {
        out[at++] = L'\\';
    }
    wmemcpy(out + at, name, nameLength + 1);
    return true;
}

bool EqualsI(const wchar_t* a, const wchar_t* b)
{
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

bool IsDigits(const wchar_t* text)
{
    if (!text || !text[0]) {
        return false;
    }
    for (const wchar_t* p = text; *p; ++p) {
        if (*p < L'0' || *p > L'9') {
            return false;
        }
    }
    return true;
}

bool SystemDllPath(const wchar_t* dllName, wchar_t* out, size_t cch)
{
    const UINT length = GetSystemDirectoryW(out, static_cast<UINT>(cch));
    if (length == 0 || length >= cch) {
        out[0] = 0;
        return false;
    }
    return JoinPath(out, dllName, out, cch);
}

bool ReadEnv(const wchar_t* name, wchar_t* out, size_t cch)
{
    out[0] = 0;
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetEnvironmentVariableW(name, out, static_cast<DWORD>(cch));
    return length > 0 && length < cch;
}

bool EnvFlag(const wchar_t* name)
{
    wchar_t value[16];
    if (!ReadEnv(name, value, 16)) {
        return false;
    }
    return EqualsI(value, L"1") || EqualsI(value, L"true") || EqualsI(value, L"yes")
        || EqualsI(value, L"on");
}

void ToUtf8(const wchar_t* in, char* out, size_t capacity)
{
    if (capacity == 0) {
        return;
    }
    out[0] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, in, -1, out, static_cast<int>(capacity), nullptr, nullptr)) {
        out[0] = 0;
    }
}

}  // namespace ht::util
