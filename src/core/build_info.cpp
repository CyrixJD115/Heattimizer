#include "core/build_info.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <winver.h>

#include "core/log.h"
#include "core/util.h"

namespace ht::build {

namespace {

constexpr size_t kEdgeBytes = 65536;         // head and tail that form the fingerprint
constexpr size_t kChunkBytes = 1024 * 1024;  // streaming chunk for the full hash
constexpr size_t kManifestBytes = 512 * 1024;

using GetFileVersionInfoSizeWFn = DWORD (WINAPI*)(LPCWSTR, LPDWORD);
using GetFileVersionInfoWFn = BOOL (WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using VerQueryValueWFn = BOOL (WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, UINT*);

struct HeapBuffer {
    void* data;
    explicit HeapBuffer(size_t size) : data(HeapAlloc(GetProcessHeap(), 0, size)) {}
    ~HeapBuffer()
    {
        if (data) {
            HeapFree(GetProcessHeap(), 0, data);
        }
    }
    HeapBuffer(const HeapBuffer&) = delete;
    HeapBuffer& operator=(const HeapBuffer&) = delete;
};

bool Seek(HANDLE file, uint64_t offset)
{
    LARGE_INTEGER where = {};
    where.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file, where, nullptr, FILE_BEGIN) != FALSE;
}

bool ReadExactly(HANDLE file, void* buffer, size_t size)
{
    uint8_t* p = static_cast<uint8_t*>(buffer);
    while (size > 0) {
        DWORD got = 0;
        const DWORD request = static_cast<DWORD>(size > 0x10000000ull ? 0x10000000ull : size);
        if (!ReadFile(file, p, request, &got, nullptr) || got == 0) {
            return false;
        }
        p += got;
        size -= got;
    }
    return true;
}

bool ParsePe(const uint8_t* head, size_t headSize, Info& info)
{
    if (headSize < sizeof(IMAGE_DOS_HEADER)) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(head);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const uint32_t ntOffset = dos->e_lfanew;
    if (ntOffset > headSize || headSize - ntOffset < sizeof(IMAGE_NT_HEADERS64)) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(head + ntOffset);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    info.machine = nt->FileHeader.Machine;
    info.sectionCount = nt->FileHeader.NumberOfSections;
    info.peTimeStamp = nt->FileHeader.TimeDateStamp;
    info.entryPointRva = nt->OptionalHeader.AddressOfEntryPoint;
    info.sizeOfImage = nt->OptionalHeader.SizeOfImage;
    return true;
}

// sha256(size || head || tail), read from an open file positioned anywhere.
bool Fingerprint(HANDLE file, uint64_t size, char (&out)[sha256::kHexSize])
{
    HeapBuffer buffer(2 * kEdgeBytes);
    if (!buffer.data) {
        log::Error("build.fingerprint: out of memory");
        return false;
    }
    auto* head = static_cast<uint8_t*>(buffer.data);
    auto* tail = head + kEdgeBytes;
    const uint64_t edge = size < kEdgeBytes ? size : kEdgeBytes;

    bool ok = Seek(file, 0) && ReadExactly(file, head, static_cast<size_t>(edge));
    ok = ok && Seek(file, size - edge) && ReadExactly(file, tail, static_cast<size_t>(edge));
    if (!ok) {
        log::Error("build.fingerprint: read failed (error %lu)", GetLastError());
        return false;
    }

    uint8_t sizeBytes[8];
    for (int i = 0; i < 8; ++i) {
        sizeBytes[i] = static_cast<uint8_t>(size >> (8 * i));
    }
    sha256::Context context;
    sha256::Init(context);
    sha256::Update(context, sizeBytes, sizeof sizeBytes);
    sha256::Update(context, head, static_cast<size_t>(edge));
    sha256::Update(context, tail, static_cast<size_t>(edge));
    uint8_t digest[sha256::kDigestSize];
    sha256::Final(context, digest);
    sha256::ToHex(digest, out);
    return true;
}

// Streams the whole file through SHA-256. Position is left at EOF.
bool FullHash(HANDLE file, char (&out)[sha256::kHexSize])
{
    HeapBuffer buffer(kChunkBytes);
    if (!buffer.data) {
        log::Error("build.sha256     : out of memory");
        return false;
    }
    if (!Seek(file, 0)) {
        return false;
    }
    sha256::Context context;
    sha256::Init(context);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(file, buffer.data, static_cast<DWORD>(kChunkBytes), &got, nullptr)) {
            log::Error("build.sha256     : read failed (error %lu)", GetLastError());
            return false;
        }
        if (got == 0) {
            break;
        }
        sha256::Update(context, buffer.data, got);
    }
    uint8_t digest[sha256::kDigestSize];
    sha256::Final(context, digest);
    sha256::ToHex(digest, out);
    return true;
}

// Finds "<Steam library>/steamapps/appmanifest_<appid>.acf" relative to the exe
// and extracts its "buildid".
void ReadSteamManifest(const wchar_t* exeDir, Info& info)
{
    wchar_t appId[32];
    if (!util::ReadEnv(L"SteamAppId", appId, 32) || !util::IsDigits(appId)) {
        wcscpy(appId, kSteamAppId);
    }

    wchar_t path[util::kPathCch];
    wchar_t name[96];
    wcscpy(name, L"appmanifest_");
    wcscat(name, appId);
    wcscat(name, L".acf");
    if (!util::JoinPath(exeDir, L"..\\..\\", path, util::kPathCch)
        || !util::JoinPath(path, name, path, util::kPathCch)) {
        return;
    }

    HANDLE file = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        log::Info("build.steam      : appid=%s, no %s two directories above the exe "
                  "(not a Steam library layout)", util::Utf8<>(appId).bytes,
            util::Utf8<>(name).bytes);
        return;
    }

    HeapBuffer text(kManifestBytes + 1);
    DWORD got = 0;
    const bool read = text.data
        && ReadFile(file, text.data, static_cast<DWORD>(kManifestBytes), &got, nullptr);
    CloseHandle(file);
    if (!read) {
        return;
    }
    static_cast<char*>(text.data)[got] = 0;

    // `"buildid"   "10351341"`: the quote after the key opens the value.
    const char* key = strstr(static_cast<const char*>(text.data), "\"buildid\"");
    const char* start = key ? strchr(key + 9, '"') : nullptr;
    const char* end = start ? strchr(start + 1, '"') : nullptr;
    const size_t length = end ? static_cast<size_t>(end - start - 1) : 0;
    if (!start || length == 0 || length >= 32) {
        log::Warn("build.steam      : %s has no usable \"buildid\"", util::Utf8<>(name).bytes);
        return;
    }
    for (size_t i = 0; i < length; ++i) {
        if (start[1 + i] < '0' || start[1 + i] > '9') {
            log::Warn("build.steam      : %s has a non-numeric \"buildid\"", util::Utf8<>(name).bytes);
            return;
        }
        info.steamBuildId[i] = static_cast<wchar_t>(start[1 + i]);
    }
    info.steamBuildId[length] = 0;
    info.hasSteamBuildId = true;
    log::Info("build.steam      : appid=%s buildid=%s (from %s)", util::Utf8<>(appId).bytes,
        util::Utf8<>(info.steamBuildId).bytes, util::Utf8<>(name).bytes);
}

bool MatchesVersion(const uint32_t (&version)[4])
{
    return version[0] == kFileVersion[0] && version[1] == kFileVersion[1]
        && version[2] == kFileVersion[2] && version[3] == kFileVersion[3];
}

void AppendReason(char (&text)[512], const char* format, ...)
{
    va_list args;
    va_start(args, format);
    if (text[0] != 0) {
        strncat(text, "; ", sizeof text - strlen(text) - 1);
    }
    vsnprintf(text + strlen(text), sizeof text - strlen(text), format, args);
    va_end(args);
}

}  // namespace

bool ReadFileVersion(const wchar_t* path, uint32_t (&out)[4])
{
    wchar_t dllPath[util::kPathCch];
    if (!util::SystemDllPath(L"version.dll", dllPath, util::kPathCch)) {
        return false;
    }
    // Resolved dynamically: version.dll is convenient, never a hard dependency.
    HMODULE versionDll = LoadLibraryW(dllPath);
    if (!versionDll) {
        return false;
    }
    const auto getSize = util::Proc<GetFileVersionInfoSizeWFn>(versionDll, "GetFileVersionInfoSizeW");
    const auto getInfo = util::Proc<GetFileVersionInfoWFn>(versionDll, "GetFileVersionInfoW");
    const auto query = util::Proc<VerQueryValueWFn>(versionDll, "VerQueryValueW");

    bool ok = false;
    if (getSize && getInfo && query) {
        const DWORD bytes = getSize(path, nullptr);
        HeapBuffer data(bytes ? bytes : 1);
        if (bytes && data.data && getInfo(path, 0, bytes, data.data)) {
            VS_FIXEDFILEINFO* fixed = nullptr;
            UINT length = 0;
            if (query(data.data, L"\\", reinterpret_cast<void**>(&fixed), &length)
                && fixed && fixed->dwSignature == 0xFEEF04BD) {
                out[0] = HIWORD(fixed->dwFileVersionMS);
                out[1] = LOWORD(fixed->dwFileVersionMS);
                out[2] = HIWORD(fixed->dwFileVersionLS);
                out[3] = LOWORD(fixed->dwFileVersionLS);
                ok = true;
            }
        }
    }
    FreeLibrary(versionDll);
    return ok;
}

bool ComputeFileSha256(const wchar_t* path, char (&out)[sha256::kHexSize])
{
    HANDLE file = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool ok = FullHash(file, out);
    CloseHandle(file);
    return ok;
}

bool Inspect(const wchar_t* exePath, const wchar_t* exeDir, config::HashMode hashMode, Info& info)
{
    info = Info();
    char path8[util::kPathCch * 4];
    util::ToUtf8(exePath, path8, sizeof path8);

    HANDLE file = CreateFileW(exePath, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        log::Error("build.exe        : cannot be opened (error %lu): %s", GetLastError(), path8);
        return false;
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0) {
        log::Error("build.exe        : cannot be measured (error %lu)", GetLastError());
        CloseHandle(file);
        return false;
    }
    info.size = static_cast<uint64_t>(size.QuadPart);

    HeapBuffer head(kEdgeBytes);
    const uint64_t headLength = info.size < kEdgeBytes ? info.size : kEdgeBytes;
    bool ok = head.data && Seek(file, 0) && ReadExactly(file, head.data, static_cast<size_t>(headLength));
    if (ok) {
        ok = ParsePe(static_cast<const uint8_t*>(head.data), static_cast<size_t>(headLength), info);
    }
    if (!ok) {
        log::Error("build.exe        : headers are not a readable PE32+ file: %s", path8);
        CloseHandle(file);
        return false;
    }

    uint64_t unixTime = info.peTimeStamp;
    const uint64_t fileTime = (unixTime + 11644473600ull) * 10000000ull;
    FILETIME stamp = {static_cast<DWORD>(fileTime), static_cast<DWORD>(fileTime >> 32)};
    SYSTEMTIME utc = {};
    FileTimeToSystemTime(&stamp, &utc);

    log::Info("build.exe        : %s", path8);
    log::Info("build.size       : %llu bytes", static_cast<unsigned long long>(info.size));
    log::Info("build.pe         : machine=0x%04x sections=%d timestamp=0x%08x "
              "(%04u-%02u-%02u %02u:%02u:%02u UTC) entry=0x%08x image=0x%08x",
        info.machine, info.sectionCount, info.peTimeStamp, utc.wYear, utc.wMonth, utc.wDay,
        utc.wHour, utc.wMinute, utc.wSecond, info.entryPointRva, info.sizeOfImage);

    if (hashMode == config::HashMode::Off) {
        log::Info("build.hash       : skipped (BuildHash=off)");
    } else if (Fingerprint(file, info.size, info.fingerprint)) {
        info.hasFingerprint = true;
        log::Info("build.fingerprint: %s", info.fingerprint);
    }
    if (hashMode == config::HashMode::Full) {
        const ULONGLONG started = GetTickCount64();
        if (FullHash(file, info.sha256)) {
            info.hasSha256 = true;
            log::Info("build.sha256     : %s (%llu ms)", info.sha256,
                static_cast<unsigned long long>(GetTickCount64() - started));
        }
    }
    CloseHandle(file);

    if (ReadFileVersion(exePath, info.version)) {
        info.hasVersion = true;
        log::Info("build.version    : %u.%u.%u.%u", info.version[0], info.version[1],
            info.version[2], info.version[3]);
    } else {
        log::Info("build.version    : none (no VERSIONINFO resource)");
    }

    if (exeDir) {
        ReadSteamManifest(exeDir, info);
    }
    return true;
}

Verdict Classify(const Info& info)
{
    if (!info.hasFingerprint) {
        if (info.hasVersion && MatchesVersion(info.version)) {
            log::Info("build.verdict    : UNVERIFIED - file version is 1.0.60.7040 but the exe "
                      "was not fingerprinted");
        } else {
            log::Info("build.verdict    : UNVERIFIED - the exe was not fingerprinted");
        }
        return Verdict::Unverified;
    }

    char reasons[512] = {};
    if (strcmp(info.fingerprint, kFingerprint) != 0) {
        AppendReason(reasons, "exe bytes are not those of the validated build");
    }
    if (!info.hasVersion) {
        AppendReason(reasons, "no file version resource");
    } else if (!MatchesVersion(info.version)) {
        AppendReason(reasons, "file version is %u.%u.%u.%u, expected 1.0.60.7040",
            info.version[0], info.version[1], info.version[2], info.version[3]);
    }
    if (info.hasSteamBuildId && !util::EqualsI(info.steamBuildId, kSteamBuildId)) {
        AppendReason(reasons, "Steam build id is %s, expected %s",
            util::Utf8<>(info.steamBuildId).bytes, util::Utf8<>(kSteamBuildId).bytes);
    }

    if (reasons[0] == 0) {
        log::Info("build.verdict    : KNOWN - Need for Speed Heat 1.0.60.7040, Steam build 10351341");
        return Verdict::Known;
    }
    log::Warn("build.verdict    : UNKNOWN - %s", reasons);
    return Verdict::Unknown;
}

}  // namespace ht::build
