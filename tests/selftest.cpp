// ht_selftest.exe - checks for every piece of Heattimizer that does not need the
// game, plus an "inspect" mode that runs build detection on any exe (read-only).
//
//   ht_selftest.exe unit
//   ht_selftest.exe sha-file <file> <expected-hex>
//   ht_selftest.exe inspect <exe>
#include <windows.h>
#include <MinHook.h>
#include <stdio.h>
#include <string.h>

#include "core/build_info.h"
#include "core/config.h"
#include "core/hooking.h"
#include "core/log.h"
#include "core/profiler.h"
#include "core/sha256.h"
#include "core/util.h"
#include "patches/cutscene_decode.h"
#include "patches/splitlock_scan.h"

using namespace ht;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, const char* detail = "")
{
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail[0] ? " - " : "", detail);
    if (!ok) {
        ++g_failed;
    }
}

bool WriteAll(const wchar_t* path, const char* text)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const DWORD length = static_cast<DWORD>(strlen(text));
    DWORD written = 0;
    const bool ok = WriteFile(file, text, length, &written, nullptr) && written == length;
    CloseHandle(file);
    return ok;
}

template <size_t kSize>
bool ReadAll(const wchar_t* path, char (&out)[kSize])
{
    out[0] = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD got = 0;
    ReadFile(file, out, sizeof out - 1, &got, nullptr);
    out[got] = 0;
    CloseHandle(file);
    return true;
}

void HashInChunks(const void* data, size_t size, size_t chunk, char (&out)[sha256::kHexSize])
{
    sha256::Context context;
    sha256::Init(context);
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t at = 0; at < size; at += chunk) {
        sha256::Update(context, p + at, size - at < chunk ? size - at : chunk);
    }
    uint8_t digest[sha256::kDigestSize];
    sha256::Final(context, digest);
    sha256::ToHex(digest, out);
}

void TestSha256()
{
    struct Vector { const char* text; const char* hex; };
    static const Vector kVectors[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    // Chunk sizes straddle the 64-byte block boundary on both sides.
    static const size_t kChunks[] = {1, 3, 7, 55, 56, 63, 64, 65, 119, 4096};
    for (const Vector& vector : kVectors) {
        bool all = true;
        for (size_t chunk : kChunks) {
            char got[sha256::kHexSize];
            HashInChunks(vector.text, strlen(vector.text), chunk, got);
            all = all && strcmp(got, vector.hex) == 0;
        }
        Check(all, "sha256: FIPS 180-4 vector", vector.text[0] ? vector.text : "(empty)");
    }
    static char million[1000000];
    memset(million, 'a', sizeof million);
    char got[sha256::kHexSize];
    HashInChunks(million, sizeof million, 65536, got);
    Check(strcmp(got, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0,
        "sha256: one million 'a'", got);
}

void TestConfig(const wchar_t* dir)
{
    wchar_t path[util::kPathCch] = {};
    util::JoinPath(dir, L"selftest.ini", path, util::kPathCch);

    config::Config cfg;
    cfg.cutsceneDecode = false;
    Check(!config::Load(path, cfg) && !cfg.cutsceneDecode && cfg.enabled
        && cfg.hashMode == config::HashMode::Fingerprint,
        "config: a missing file leaves the defaults untouched");

    Check(WriteAll(path,
        "; comment\n"
        "[General]\n"
        "Enabled=off\n"
        "LogLevel=DEBUG\n"
        "BuildHash=full\n"
        "[Patches]\n"
        "CutsceneDecode=0\n"
        "CpuThreads=false\n"
        "DevConsole=yes\n"
        "Dlss=1\n"
        "UnknownKey=1\n"
        "[Diagnostics]\n"
        "ProfileSeconds=90\n"
        "ProfileMode=Uniform\n"), "config: fixture written");
    cfg = config::Config();
    Check(config::Load(path, cfg), "config: file is read");
    Check(!cfg.enabled && cfg.logLevel == log::Level::Debug && cfg.hashMode == config::HashMode::Full,
        "config: [General] Enabled / LogLevel / BuildHash");
    Check(!cfg.cutsceneDecode && !cfg.cpuThreads && cfg.devConsole && cfg.dlss,
        "config: [Patches] switches");
    Check(cfg.profileSeconds == 90 && cfg.profileUniform,
        "config: [Diagnostics] ProfileSeconds / ProfileMode");
    Check(!config::Config().profileUniform, "config: the profiler follows CPU time by default");

    Check(WriteAll(path, "[General]\nEnabled=maybe\nLogLevel=whatever\nBuildHash=sideways\n"
                         "[Diagnostics]\nProfileMode=sometimes\n"),
        "config: fixture rewritten");
    cfg = config::Config();
    Check(config::Load(path, cfg) && cfg.enabled && cfg.logLevel == log::Level::Info
        && cfg.hashMode == config::HashMode::Fingerprint && !cfg.profileUniform,
        "config: unparseable values fall back to the defaults");
    DeleteFileW(path);
}

void TestEnv()
{
    SetEnvironmentVariableW(L"HT_TEST_FLAG", L"YES");
    Check(util::EnvFlag(L"HT_TEST_FLAG"), "env: YES is a set flag");
    SetEnvironmentVariableW(L"HT_TEST_FLAG", L"0");
    Check(!util::EnvFlag(L"HT_TEST_FLAG"), "env: 0 is a clear flag");
    SetEnvironmentVariableW(L"HT_TEST_FLAG", nullptr);
    Check(!util::EnvFlag(L"HT_TEST_FLAG"), "env: unset is a clear flag");
}

void TestLog(const wchar_t* dir)
{
    wchar_t path[util::kPathCch] = {};
    wchar_t previous[util::kPathCch] = {};
    util::JoinPath(dir, L"selftest.log", path, util::kPathCch);
    util::JoinPath(dir, L"selftest.prev.log", previous, util::kPathCch);
    DeleteFileW(previous);
    Check(WriteAll(path, "previous run"), "log: previous log seeded");

    Check(log::Open(path, true), "log: opens");
    log::Info("number=%llu hex=%08x wide=%s", 18446744073709551615ull, 0xDEADBEEFu,
        util::Utf8<>(L"caf\u00e9 \\dir\\x").bytes);
    log::Debug("hidden at info level");
    log::Close();

    char text[8192];
    Check(ReadAll(path, text), "log: written");
    Check(strstr(text, "[info] number=18446744073709551615 hex=deadbeef wide=caf\xc3\xa9 \\dir\\x\r\n") != nullptr,
        "log: 64-bit, hex, UTF-8 and wide text are formatted", strstr(text, "number="));
    Check(strstr(text, "[debug]") == nullptr, "log: below-level lines are dropped");
    Check(ReadAll(previous, text) && strcmp(text, "previous run") == 0,
        "log: the earlier log was rotated, not destroyed");

    Check(WriteAll(path, "truncation"), "log: long line fixture");
    log::Open(path, true);
    // 1100 wide characters = 2200 bytes of UTF-8: overflows the 2048-byte line.
    wchar_t wide[1100];
    for (int i = 0; i < 1099; ++i) {
        wide[i] = 0x00E9;
    }
    wide[1099] = 0;
    log::Info("%s", util::Utf8<8192>(wide).bytes);
    log::Close();
    bool validUtf8 = ReadAll(path, text);
    const unsigned char* p = reinterpret_cast<const unsigned char*>(strstr(text, "[info] "));
    if (!p) {
        validUtf8 = false;
    } else {
        p += 7;
        while (*p != '\r') {
            if (*p != 0xC3 || p[1] != 0xA9) {
                validUtf8 = false;
                break;
            }
            p += 2;
        }
    }
    Check(validUtf8, "log: a truncated line is still valid UTF-8");

    log::Open(path, true);  // left open for the remaining tests (echo is on)
}

__attribute__((noinline)) int HookTarget(int value)
{
    return value + 1;
}

using HookTargetFn = int (*)(int);
HookTargetFn g_realTarget = nullptr;

int HookDetour(int value)
{
    return g_realTarget(value) * 10;
}

using GetTickCountFn = DWORD (WINAPI*)();
GetTickCountFn g_realGetTickCount = nullptr;

DWORD WINAPI GetTickCountDetour()
{
    return 0xDEADBEEFu;
}

void TestMinHook()
{
    Check(hooking::Initialize() && hooking::Initialize(), "minhook: initialises (idempotent)");

    volatile HookTargetFn target = &HookTarget;
    MH_STATUS status = MH_CreateHook(reinterpret_cast<LPVOID>(&HookTarget),
        reinterpret_cast<LPVOID>(&HookDetour), reinterpret_cast<LPVOID*>(&g_realTarget));
    Check(status == MH_OK, "minhook: MH_CreateHook on own code", MH_StatusToString(status));
    status = MH_EnableHook(reinterpret_cast<LPVOID>(&HookTarget));
    Check(status == MH_OK && target(1) == 20, "minhook: detour is live",
        MH_StatusToString(status));
    status = MH_DisableHook(reinterpret_cast<LPVOID>(&HookTarget));
    Check(status == MH_OK && target(1) == 2, "minhook: original is restored",
        MH_StatusToString(status));

    // A system DLL: exercises the trampoline allocation near kernel32 and the
    // suspended-thread rewrite, i.e. everything a real detour will need.
    status = MH_CreateHook(reinterpret_cast<LPVOID>(&GetTickCount),
        reinterpret_cast<LPVOID>(&GetTickCountDetour), reinterpret_cast<LPVOID*>(&g_realGetTickCount));
    Check(status == MH_OK, "minhook: MH_CreateHook on kernel32!GetTickCount",
        MH_StatusToString(status));
    status = MH_EnableHook(reinterpret_cast<LPVOID>(&GetTickCount));
    Check(status == MH_OK && GetTickCount() == 0xDEADBEEFu, "minhook: system call is hooked",
        MH_StatusToString(status));
    Check(g_realGetTickCount != nullptr && g_realGetTickCount() != 0xDEADBEEFu,
        "minhook: trampoline reaches the original");
    MH_DisableHook(reinterpret_cast<LPVOID>(&GetTickCount));
    Check(GetTickCount() != 0xDEADBEEFu, "minhook: system call is restored");

    hooking::Shutdown();
}

void TestBuildInspect()
{
    wchar_t exe[util::kPathCch] = {};
    wchar_t dir[util::kPathCch] = {};
    util::ExePath(exe, util::kPathCch);
    util::DirName(exe, dir, util::kPathCch);

    build::Info full;
    Check(build::Inspect(exe, dir, config::HashMode::Full, full), "build: inspects its own image");
    Check(full.machine == 0x8664 && full.size > 0 && full.hasFingerprint && full.hasSha256,
        "build: PE fields and both hashes are filled");
    Check(build::Classify(full) == build::Verdict::Unknown,
        "build: the test binary is not mistaken for the game");

    build::Info again;
    build::Inspect(exe, nullptr, config::HashMode::Fingerprint, again);
    Check(full.hasFingerprint && strcmp(full.fingerprint, again.fingerprint) == 0,
        "build: fingerprint is stable across modes");
}

void TestSplitLockScan()
{
    // A synthetic page of code at 0x140000000. Cache lines end at 0x3f, 0x7f, 0xbf.
    alignas(64) uint8_t code[256] = {};
    const uintptr_t base = 0x140000000ull;
    const auto put32 = [](uint8_t* p, int32_t v) {
        const uint32_t u = static_cast<uint32_t>(v);
        p[0] = static_cast<uint8_t>(u);
        p[1] = static_cast<uint8_t>(u >> 8);
        p[2] = static_cast<uint8_t>(u >> 16);
        p[3] = static_cast<uint8_t>(u >> 24);
    };
    // (1) xchg ax,[rip+d]: 2-byte target at 0x3f, across a cache line.
    code[0x10] = 0x66; code[0x11] = 0x87; code[0x12] = 0x05; put32(code + 0x13, 0x3f - 0x17);
    // (2) the same instruction with an aligned target: not a split lock.
    code[0x20] = 0x66; code[0x21] = 0x87; code[0x22] = 0x05; put32(code + 0x23, 0x40 - 0x27);
    // (3) the 64-bit form: 8-byte target at 0x7f.
    code[0x30] = 0x48; code[0x31] = 0x87; code[0x32] = 0x05; put32(code + 0x33, 0x7f - 0x37);
    // (4) lock inc dword [rip+d]: 4-byte target at 0x7d.
    code[0x40] = 0xf0; code[0x41] = 0xff; code[0x42] = 0x05; put32(code + 0x43, 0x7d - 0x47);
    // (5) lock add word [rip+d] behind a REX prefix: 2-byte target at 0x7f.
    code[0x50] = 0xf0; code[0x51] = 0x66; code[0x52] = 0x41; code[0x53] = 0x01;
    code[0x54] = 0x05; put32(code + 0x55, 0x7f - 0x59);
    // (6) lock cmpxchg [rip+d]: 4-byte target at 0x7d.
    code[0x60] = 0xf0; code[0x61] = 0x0f; code[0x62] = 0xb1; code[0x63] = 0x05;
    put32(code + 0x64, 0x7d - 0x68);
    // (7) a target outside the image: ignored.
    code[0x70] = 0x87; code[0x71] = 0x05; put32(code + 0x72, 0x7fffffff);
    // (8) F0 in front of a mov, which cannot be locked: ignored.
    code[0x80] = 0xf0; code[0x81] = 0x8b; code[0x82] = 0x05; put32(code + 0x83, 0x7f - 0x88);
    // (9) F0 FF 15 is a call, not an atomic operation: ignored.
    code[0x90] = 0xf0; code[0x91] = 0xff; code[0x92] = 0x15; put32(code + 0x93, 0x7f - 0x98);
    // (10) lock inc with an aligned target: ignored.
    code[0xa0] = 0xf0; code[0xa1] = 0xff; code[0xa2] = 0x05; put32(code + 0xa3, 0x80 - 0xa7);
    // (11) the 32-bit form: 4-byte target at 0xbf.
    code[0xb0] = 0x87; code[0xb1] = 0x05; put32(code + 0xb2, 0xbf - 0xb6);
    // (12) xchg r8d,[rip+d] (REX.R, no W): 4-byte target at 0xbe, not 64-bit.
    code[0xc0] = 0x44; code[0xc1] = 0x87; code[0xc2] = 0x05; put32(code + 0xc3, 0xbe - 0xc7);
    // (13) xchg r8,[rip+d] (REX.W+R): 8-byte target at 0xbb.
    code[0xd0] = 0x4c; code[0xd1] = 0x87; code[0xd2] = 0x05; put32(code + 0xd3, 0xbb - 0xd7);

    splitlock::Candidate found[32];
    size_t total = 0;
    const size_t n = splitlock::Scan(code, sizeof code, base, base, sizeof code, found, 32, total);
    char detail[64];
    snprintf(detail, sizeof detail, "found %u of 8", static_cast<unsigned>(n));
    Check(n == 8 && total == 8, "splitlock: exactly the eight real ones are found", detail);

    struct Expected { int site; int length; int target; int size; splitlock::Kind kind; };
    static const Expected kExpected[] = {
        {0x10, 7, 0x3f, 2, splitlock::Kind::Xchg16},
        {0x30, 7, 0x7f, 8, splitlock::Kind::Xchg64},
        {0xb0, 6, 0xbf, 4, splitlock::Kind::Xchg32},
        {0xc0, 7, 0xbe, 4, splitlock::Kind::Xchg32},
        {0xd0, 7, 0xbb, 8, splitlock::Kind::Xchg64},
        {0x40, 7, 0x7d, 4, splitlock::Kind::Locked},
        {0x50, 9, 0x7f, 2, splitlock::Kind::Locked},
        {0x60, 8, 0x7d, 4, splitlock::Kind::Locked},
    };
    bool all = n == 8;
    for (size_t i = 0; i < n && i < 8; ++i) {
        all = all && found[i].site == base + kExpected[i].site
            && found[i].length == kExpected[i].length
            && found[i].target == base + kExpected[i].target
            && found[i].operandSize == kExpected[i].size && found[i].kind == kExpected[i].kind;
    }
    Check(all, "splitlock: instruction, target, operand size and kind are right");

    memcpy(code + 0xd0, splitlock::kCutsceneOriginal, 7);
    memcpy(code + 0xe0, splitlock::kCutsceneOriginal, 7);
    uintptr_t hits[8];
    size_t hitsTotal = 0;
    const size_t h = splitlock::FindAll(code, sizeof code, splitlock::kCutsceneOriginal, 7, base,
        hits, 8, hitsTotal);
    Check(h == 2 && hits[0] == base + 0xd0 && hits[1] == base + 0xe0,
        "splitlock: the signature is found at every copy");
}

void TestCutscenePatch()
{
    // An image that plays the game's: the validated instruction in executable
    // memory, and the word its disp32 points to, 36 MB further on. The word is
    // aligned here on purpose, so the test never executes a real split lock.
    const size_t kImage = 64u << 20;
    uint8_t* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, kImage, MEM_RESERVE, PAGE_NOACCESS));
    if (!image) {
        Check(false, "cutscene: VirtualAlloc failed");
        return;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    VirtualAlloc(image, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    const uintptr_t site = base + 0x100;
    const uintptr_t target = site + 7 + 0x0229995dull;
    VirtualAlloc(reinterpret_cast<void*>(target & ~static_cast<uintptr_t>(0xfff)), 4096,
        MEM_COMMIT, PAGE_READWRITE);

    // A stub that runs it:  mov ax, 0x1234 ; <instruction> ; ret
    image[0xfc] = 0x66; image[0xfd] = 0xb8; image[0xfe] = 0x34; image[0xff] = 0x12;
    memcpy(image + 0x100, splitlock::kCutsceneOriginal, 7);
    image[0x107] = 0xc3;
    FlushInstructionCache(GetCurrentProcess(), image, 4096);
    using Stub = uint16_t (*)();
    const Stub stub = reinterpret_cast<Stub>(image + 0xfc);
    auto* word = reinterpret_cast<uint16_t*>(target);

    *word = 0xabcd;
    const uint16_t before = stub();
    Check(before == 0xabcd && *word == 0x1234,
        "cutscene: before - xchg stores AX and returns the old value");

    Check(!patches::RunCutsceneDecode(base, 4096, 0, 0x999, nullptr)
        && memcmp(image + 0x100, splitlock::kCutsceneOriginal, 7) == 0,
        "cutscene: a mismatching expected RVA refuses and leaves the code alone");

    memcpy(image + 0x120, image + 0x100, 7);
    Check(!patches::RunCutsceneDecode(base, 4096, 0, 0, nullptr)
        && memcmp(image + 0x100, splitlock::kCutsceneOriginal, 7) == 0
        && memcmp(image + 0x120, splitlock::kCutsceneOriginal, 7) == 0,
        "cutscene: two copies of the signature are refused (never guess)");
    memset(image + 0x120, 0, 16);

    Check(patches::RunCutsceneDecode(base, 4096, 0, 0, nullptr)
        && memcmp(image + 0x100, splitlock::kCutscenePatched, 7) == 0,
        "cutscene: found once, patched and read back");
    *word = 0xabcd;
    const uint16_t after = stub();
    Check(after == 0x1234 && *word == 0x1234,
        "cutscene: after - a plain store: memory updated, AX untouched");

    Check(!patches::RunCutsceneDecode(base, 4096, 0, 0, nullptr)
        && memcmp(image + 0x100, splitlock::kCutscenePatched, 7) == 0,
        "cutscene: nothing to patch once the signature is gone");
    VirtualFree(image, 0, MEM_RELEASE);
}

void TestDecodeLock()
{
    uint64_t registers[16] = {};  // RAX RCX RDX RBX RSP RBP RSI RDI R8..R15
    splitlock::Lock lock;
    const uintptr_t base = 0x140000000ull;

    const uint8_t kernelSite[] = {0x87, 0x15, 0x78, 0xd7, 0x90, 0x0c, 0x0f, 0x10, 0x06};
    Check(splitlock::DecodeLock(kernelSite, sizeof kernelSite, base + 0x6cfc041, registers, lock)
        && lock.length == 6 && lock.operandSize == 4 && lock.kind == splitlock::Kind::Xchg32
        && lock.target == base + 0x136097bf && splitlock::Straddles(lock.target, lock.operandSize),
        "decode: the kernel-reported xchg edx,[rip+d] hits a word across a cache line");

    const uint8_t heapSite[] = {0x4d, 0x87, 0x98, 0x10, 0x06, 0x00, 0x00};  // xchg r11,[r8+0x610]
    registers[8] = 0x2000002afull;  // the field then starts at byte 63 of a cache line
    Check(splitlock::DecodeLock(heapSite, sizeof heapSite, base + 0xb201a02, registers, lock)
        && lock.length == 7 && lock.operandSize == 8 && lock.kind == splitlock::Kind::Xchg64
        && lock.target == registers[8] + 0x610 && splitlock::Straddles(lock.target, 8),
        "decode: the kernel's heap-based xchg r11,[r8+0x610]");

    // REX.W alone (48) and W+R (4C) are 64-bit; R alone (44) stays 32-bit.
    // Real hot sites from the second profile (rva 0x0085e71a7 and 0x00a930868).
    const uint8_t rexW[] = {0x48, 0x87, 0x0d, 0xd0, 0x1a, 0x55, 0x03};  // xchg rcx,[rip+d]
    Check(splitlock::DecodeLock(rexW, sizeof rexW, base + 0x85e71a7, registers, lock)
        && lock.length == 7 && lock.operandSize == 8 && lock.kind == splitlock::Kind::Xchg64
        && lock.target == base + 0xbb38c7e,
        "decode: 48 87 0D is xchg rcx (REX.W alone means 64-bit)");
    const uint8_t rexWR[] = {0x4c, 0x87, 0x05, 0x50, 0xdb, 0xe7, 0x05};  // xchg r8,[rip+d]
    Check(splitlock::DecodeLock(rexWR, sizeof rexWR, base + 0xa930868, registers, lock)
        && lock.length == 7 && lock.operandSize == 8 && lock.kind == splitlock::Kind::Xchg64
        && lock.target == base + 0x107ae3bf,
        "decode: 4C 87 05 is xchg r8, not r8d");
    const uint8_t rexR[] = {0x44, 0x87, 0x05, 0x50, 0xdb, 0xe7, 0x05};  // xchg r8d,[rip+d]
    Check(splitlock::DecodeLock(rexR, sizeof rexR, base + 0xa930868, registers, lock)
        && lock.length == 7 && lock.operandSize == 4 && lock.kind == splitlock::Kind::Xchg32,
        "decode: 44 87 05 is xchg r8d (REX.R does not widen)");
    const uint8_t rexB[] = {0xf0, 0x41, 0x0f, 0xb1, 0x05, 0x00, 0x00, 0x00, 0x00};
    Check(splitlock::DecodeLock(rexB, sizeof rexB, base, registers, lock)
        && lock.operandSize == 4 && lock.kind == splitlock::Kind::Locked,
        "decode: lock cmpxchg behind REX.B alone is 32-bit");

    const uint8_t cutscene[] = {0x66, 0x87, 0x05, 0x5d, 0x99, 0x29, 0x02};
    Check(splitlock::DecodeLock(cutscene, sizeof cutscene, base + 0x0e6d749b, registers, lock)
        && lock.length == 7 && lock.operandSize == 2 && lock.kind == splitlock::Kind::Xchg16
        && lock.target == base + 0x10970dff && splitlock::Straddles(lock.target, 2),
        "decode: the cutscene instruction");

    const uint8_t sib[] = {0xf0, 0x01, 0x54, 0xc1, 0x10};  // lock add [rcx+rax*8+0x10], edx
    registers[0] = 0x1000;
    registers[1] = 0x2000;
    Check(splitlock::DecodeLock(sib, sizeof sib, base + 0x1000, registers, lock)
        && lock.length == 5 && lock.operandSize == 4 && lock.kind == splitlock::Kind::Locked
        && lock.target == 0x2000 + 0x1000 * 8 + 0x10 && !splitlock::Straddles(lock.target, 4),
        "decode: lock add [rcx+rax*8+0x10], edx (an SIB operand)");

    const uint8_t betweenRegisters[] = {0x87, 0xc8};  // xchg eax, ecx
    Check(!splitlock::DecodeLock(betweenRegisters, sizeof betweenRegisters, base, registers, lock),
        "decode: xchg between registers is not a lock");

    const uint8_t plainLoad[] = {0x8b, 0x05, 0x78, 0xd7, 0x90, 0x0c};  // mov eax,[rip+d]
    Check(!splitlock::DecodeLock(plainLoad, sizeof plainLoad, base, registers, lock),
        "decode: mov is not a lock");

    const uint8_t call[] = {0xf0, 0xff, 0x15, 0x78, 0xd7, 0x90, 0x0c};  // "lock call": not atomic
    Check(!splitlock::DecodeLock(call, sizeof call, base, registers, lock),
        "decode: a lock prefix on a call is not an atomic access");
}

uint8_t* g_spinPage = nullptr;

DWORD WINAPI SpinUntilFlag(LPVOID)
{
    using SetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    if (const auto setName = util::Proc<SetThreadDescriptionFn>(
            GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")) {
        setName(GetCurrentThread(), L"Spinner7");
    }
    using Spin = void (*)();
    reinterpret_cast<Spin>(g_spinPage + 0x100)();
    return 0;
}

// Builds a thread that spins on a locked exchange of the 32-bit word at
// `wordOffset` of a fresh page, samples the process for two seconds, and
// returns the profiler's report.
//   spin: mov eax,1 ; xchg eax,[rip+d] ; mov al,[rip+flag] ; test al,al ; jz spin ; ret
// The stop flag sits outside every exchanged word.
// An idle thread beside the spinner: Mode::Cpu must leave it alone.
DWORD WINAPI Idle(LPVOID event)
{
    WaitForSingleObject(static_cast<HANDLE>(event), INFINITE);
    return 0;
}

bool SampleSpinner(uintptr_t wordOffset, profile::Mode mode, char (&report)[16384])
{
    uint8_t* page = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) {
        return false;
    }
    const uint8_t code[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0x87, 0x05, 0, 0, 0, 0, 0x8a, 0x05,
        0, 0, 0, 0, 0x84, 0xc0, 0x74, 0xeb, 0xc3};
    const uint32_t wordDisp = static_cast<uint32_t>(wordOffset) - 0x10b;
    const uint32_t flagDisp = 0x210 - 0x111;
    memcpy(page + 0x100, code, sizeof code);
    memcpy(page + 0x107, &wordDisp, 4);
    memcpy(page + 0x10d, &flagDisp, 4);
    FlushInstructionCache(GetCurrentProcess(), page, 4096);
    g_spinPage = page;

    wchar_t path[util::kPathCch] = {};
    util::ExePath(path, util::kPathCch);
    util::DirName(path, path, util::kPathCch);
    util::JoinPath(path, L"selftest.log", path, util::kPathCch);
    log::Open(path, true);  // a fresh log, so the report is easy to find

    HANDLE wake = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE idle = CreateThread(nullptr, 0, Idle, wake, 0, nullptr);
    HANDLE spinner = CreateThread(nullptr, 0, SpinUntilFlag, nullptr, 0, nullptr);
    const bool ran = profile::Run(reinterpret_cast<uintptr_t>(page), 4096, 3, mode, nullptr);
    page[0x210] = 1;
    SetEvent(wake);
    WaitForSingleObject(idle, 10000);
    CloseHandle(idle);
    CloseHandle(wake);
    const DWORD waited = WaitForSingleObject(spinner, 10000);
    CloseHandle(spinner);
    VirtualFree(page, 0, MEM_RELEASE);
    // The log is open for writing only; close it to read the report back.
    log::Close();
    report[0] = 0;
    const bool read = ReadAll(path, report);
    log::Open(path, false);  // keep logging for the tests that follow
    return ran && waited == WAIT_OBJECT_0 && read;
}

void TestProfiler()
{
    char report[16384];
    if (!SampleSpinner(0x200, profile::Mode::Uniform, report)) {  // 0x200: one cache line
        Check(false, "profiler: could not run");
        return;
    }
    Check(strstr(report, "profile         : last 3 s") != nullptr
        && strstr(report, "kernel split_lock_mitigate=") != nullptr,
        "profiler: wrote a report, with the kernel's split_lock_mitigate setting");
    Check(strstr(report, "rva 0x00000010b") != nullptr
        && strstr(report, "stopped right after a locked access") != nullptr,
        "profiler: a thread stopped right after a locked instruction is recognised");
    Check(strstr(report, "no thread was stopped at or right after a split-lock instruction")
          != nullptr,
        "profiler: an aligned locked access is not called a split lock");
}

void TestProfilerSplitLock()
{
    // 0x23f: the word's second byte is the first of the next cache line, so
    // every iteration executes a real split lock. The kernel will log one line
    // for ht_selftest.exe; that is the point of the test.
    char report[16384];
    if (!SampleSpinner(0x23f, profile::Mode::Uniform, report)) {
        Check(false, "profiler: could not run");
        return;
    }
    Check(strstr(report, "rva 0x000000105") != nullptr,
        "profiler: the split lock itself is named as the hot spot", report);
    Check(strstr(report, "no thread was stopped at or right after a split-lock instruction") == nullptr,
        "profiler: a real split lock is reported as one");
}

// Mode::Cpu: the samples follow CPU time, so nearly all of them land on the
// spinner, in the spin page; the idle thread and the main thread get none.
void TestProfilerCpu()
{
    char report[16384];
    if (!SampleSpinner(0x200, profile::Mode::Cpu, report)) {
        Check(false, "profiler cpu: could not run");
        return;
    }
    Check(strstr(report, "mode cpu") != nullptr && strstr(report, "CPU time, last 3 s") != nullptr,
        "profiler cpu: reports CPU time per thread", report);
    const char* group = strstr(report, "Spinner*");
    double cores = 0;
    Check(group && sscanf(group + 8, "%lf", &cores) == 1 && cores > 0.7 && cores < 1.3,
        "profiler cpu: the spinning thread is one busy core, grouped as Spinner*", group);
    const char* game = strstr(report, "in game code ");
    double share = 0;
    Check(game && sscanf(game + 13, "%lf", &share) == 1 && share >= 90.0,
        "profiler cpu: the samples follow the CPU into the spin loop", game);
    Check(strstr(report, "hottest regions of game code") != nullptr
            && strstr(report, "rva 0x000000100-0x000000200") != nullptr,
        "profiler cpu: the spin loop is one hot region");
}

int Unit()
{
    wchar_t exe[util::kPathCch] = {};
    wchar_t dir[util::kPathCch] = {};
    util::ExePath(exe, util::kPathCch);
    util::DirName(exe, dir, util::kPathCch);

    TestSha256();
    TestConfig(dir);
    TestEnv();
    TestLog(dir);
    TestMinHook();
    TestBuildInspect();
    TestSplitLockScan();
    TestCutscenePatch();
    TestDecodeLock();
    TestProfiler();
    TestProfilerSplitLock();
    TestProfilerCpu();
    log::Close();

    printf("%s: %d failure(s)\n", g_failed ? "FAIL" : "PASS", g_failed);
    return g_failed ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv)
{
    log::SetEcho(true);

    if (argc == 2 && strcmp(argv[1], "unit") == 0) {
        return Unit();
    }
    if (argc == 4 && strcmp(argv[1], "sha-file") == 0) {
        wchar_t path[util::kPathCch];
        MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, path, util::kPathCch);
        char got[sha256::kHexSize] = {};
        const bool ok = build::ComputeFileSha256(path, got);
        Check(ok && strcmp(got, argv[3]) == 0, "sha256: whole file matches sha256sum", got);
        return ok && strcmp(got, argv[3]) == 0 ? 0 : 1;
    }
    if (argc == 3 && strcmp(argv[1], "inspect") == 0) {
        // Read-only look at any exe: both hashes, version, Steam build, verdict.
        wchar_t path[util::kPathCch] = {};
        wchar_t dir[util::kPathCch] = {};
        MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, path, util::kPathCch);
        util::DirName(path, dir, util::kPathCch);
        build::Info info;
        if (!build::Inspect(path, dir, config::HashMode::Full, info)) {
            return 1;
        }
        const build::Verdict verdict = build::Classify(info);
        const char* name = verdict == build::Verdict::Known      ? "KNOWN"
                         : verdict == build::Verdict::Unknown   ? "UNKNOWN"
                                                               : "UNVERIFIED";
        printf("RESULT verdict=%s\n", name);
        return 0;
    }
    fprintf(stderr,
        "usage: ht_selftest.exe unit\n"
        "       ht_selftest.exe sha-file <file> <expected-sha256-hex>\n"
        "       ht_selftest.exe inspect <exe>\n");
    return 2;
}
