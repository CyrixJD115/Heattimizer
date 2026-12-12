#include "core/app.h"

#include <windows.h>
#include <stdio.h>

#include "core/build_info.h"
#include "core/config.h"
#include "core/hooking.h"
#include "core/log.h"
#include "core/profiler.h"
#include "core/util.h"
#include "patches/cutscene_decode.h"
#include "proxy/dxgi_proxy.h"
#include "version.h"

namespace ht::app {

namespace {

constexpr wchar_t kDisableEnv[] = L"HEATTIMIZER_DISABLE";
constexpr wchar_t kLogName[] = L"Heattimizer.log";
constexpr wchar_t kForeignLogName[] = L"Heattimizer.other.log";
constexpr wchar_t kIniName[] = L"Heattimizer.ini";

// M2, CutsceneDecode: how long to keep looking for the instruction while the
// game unpacks its code, and where the validated build has it. The address is
// only a veto: the site is located by its bytes, never by it.
constexpr uint32_t kCutsceneSearchMs = 330000;
constexpr uintptr_t kCutsceneRva = 0x0e6d749bull;

// Identifies this DLL as Heattimizer's. scripts/uninstall-proton.sh greps for
// it before it is willing to delete a dxgi.dll.
const char kMarker[] =
    "HEATTIMIZER_PROXY_MARKER/" HEATTIMIZER_VERSION_STRING "/" HEATTIMIZER_MILESTONE;

// Same layout as RTL_OSVERSIONINFOW.
struct OsVersionInfo {
    ULONG size;
    ULONG major;
    ULONG minor;
    ULONG build;
    ULONG platformId;
    WCHAR csd[128];
};

using PathText = util::Utf8<util::kPathCch * 4>;  // a path, as UTF-8

HINSTANCE g_selfModule = nullptr;
HANDLE g_worker = nullptr;
volatile LONG g_stop = 0;

bool IsStopping()
{
    return InterlockedCompareExchange(&g_stop, 0, 0) != 0;
}

void DescribeHost(char* out, size_t capacity)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        // Wine exports these and Proton inherits them; real Windows does not.
        const auto wineVersion = util::Proc<const char* (*)(void)>(ntdll, "wine_get_version");
        if (wineVersion) {
            const auto wineBuild = util::Proc<const char* (*)(void)>(ntdll, "wine_get_build_id");
            snprintf(out, capacity, "Wine %s (%s)", wineVersion(),
                wineBuild ? wineBuild() : "unknown build");
            return;
        }
        const auto rtlGetVersion = util::Proc<LONG (*)(OsVersionInfo*)>(ntdll, "RtlGetVersion");
        OsVersionInfo info = {};
        info.size = sizeof info;
        if (rtlGetVersion && rtlGetVersion(&info) == 0) {
            snprintf(out, capacity, "Windows NT %lu.%lu build %lu",
                info.major, info.minor, info.build);
            return;
        }
    }
    snprintf(out, capacity, "unknown");
}

void LogHeader(const wchar_t* exePath)
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    log::Info("=== Heattimizer %s (%s) - %04u-%02u-%02u %02u:%02u:%02u local ===",
        HEATTIMIZER_VERSION_STRING, HEATTIMIZER_MILESTONE, now.wYear, now.wMonth, now.wDay,
        now.wHour, now.wMinute, now.wSecond);
    log::Info("mod_build       : git=%s config=%s compiled=%s %s compiler=%s",
        HEATTIMIZER_GIT_DESC,
        sizeof(HEATTIMIZER_BUILD_TYPE) > 1 ? HEATTIMIZER_BUILD_TYPE : "unset",
        __DATE__, __TIME__, HEATTIMIZER_COMPILER);
    log::Info("marker          : %s", kMarker);

    wchar_t self[util::kPathCch] = {};
    GetModuleFileNameW(g_selfModule, self, util::kPathCch);
    log::Info("self            : %s", PathText(self).bytes);

    log::Info("process         : pid=%lu exe=%s", GetCurrentProcessId(), PathText(exePath).bytes);

    char host[256];
    DescribeHost(host, sizeof host);
    log::Info("host            : %s", host);

    wchar_t appId[64] = {};
    wchar_t tool[512] = {};
    const bool hasAppId = util::ReadEnv(L"SteamAppId", appId, 64);
    const bool hasTool = util::ReadEnv(L"STEAM_COMPAT_TOOL_PATHS", tool, 512);
    if (hasAppId || hasTool) {
        log::Info("steam           : appid=%s compat_tool=%s", hasAppId ? PathText(appId).bytes : "-",
            hasTool ? PathText(tool).bytes : "-");
    }
}

// The startup sequence: header, proxy status, config, kill-switch, build
// detection, hook library, patches.
void Run(const wchar_t* exePath, const wchar_t* exeDir)
{
    LogHeader(exePath);
    proxy::Report();

    config::Config cfg;
    wchar_t iniPath[util::kPathCch] = {};
    const bool haveIni =
        util::JoinPath(exeDir, kIniName, iniPath, util::kPathCch) && config::Load(iniPath, cfg);
    log::SetLevel(cfg.logLevel);
    log::Info("config          : %s", haveIni ? PathText(iniPath).bytes
                                              : "no Heattimizer.ini next to the exe - using defaults");
    log::Info("config          : Enabled=%u LogLevel=%s BuildHash=%s", cfg.enabled ? 1u : 0u,
        log::LevelName(cfg.logLevel), config::ToString(cfg.hashMode));
    log::Info("patches         : switches CutsceneDecode=%u CpuThreads=%u DevConsole=%u Dlss=%u "
              "(CpuThreads, DevConsole and Dlss have no effect yet)",
        cfg.cutsceneDecode ? 1u : 0u, cfg.cpuThreads ? 1u : 0u, cfg.devConsole ? 1u : 0u,
        cfg.dlss ? 1u : 0u);

    const char* disabled = nullptr;
    if (util::EnvFlag(kDisableEnv)) {
        disabled = "kill-switch HEATTIMIZER_DISABLE=1";
    } else if (!cfg.enabled) {
        disabled = "Heattimizer.ini [General] Enabled=0";
    }

    // Build detection still runs when disabled, minus anything that costs time.
    build::Info info;
    build::Inspect(exePath, exeDir,
        disabled ? config::HashMode::Off : cfg.hashMode, info);
    const build::Verdict verdict = build::Classify(info);

    if (disabled) {
        log::Info("FINAL STATE: DISABLED (%s) - proxy loaded and forwarding, nothing else touched",
            disabled);
        return;
    }

    if (!hooking::Initialize()) {
        log::Error("FINAL STATE: FAILED - hook library unavailable, running vanilla, nothing patched");
        return;
    }

    // ---- patches -------------------------------------------------------
    const char* cutscene = "off (Heattimizer.ini)";
    bool applied = false;
    if (cfg.cutsceneDecode) {
        uintptr_t base = 0;
        size_t size = 0;
        if (verdict != build::Verdict::Known) {
            log::Warn("patch.cutscene  : UNSUPPORTED - this is not the validated build; "
                      "the game's memory is not touched");
            cutscene = "UNSUPPORTED";
        } else if (!patches::MainImage(base, size)) {
            log::Error("patch.cutscene  : the executable's headers cannot be read - nothing patched");
            cutscene = "not applied";
        } else if (patches::RunCutsceneDecode(base, size, kCutsceneSearchMs, kCutsceneRva,
                     IsStopping)) {
            cutscene = "APPLIED";
            applied = true;
        } else {
            cutscene = "not applied";
        }
    }

    if (applied) {
        log::Info("FINAL STATE: ACTIVE - 1 patch applied (CutsceneDecode)");
    } else {
        log::Info("FINAL STATE: ACTIVE - 0 patches applied (CutsceneDecode: %s)", cutscene);
    }

    // ---- diagnostics (optional; patches nothing) ------------------------
    if (cfg.profileSeconds > 0 && verdict == build::Verdict::Known) {
        uintptr_t base = 0;
        size_t size = 0;
        if (patches::MainImage(base, size)) {
            profile::Run(base, size, cfg.profileSeconds,
                cfg.profileUniform ? profile::Mode::Uniform : profile::Mode::Cpu, IsStopping);
        }
    }
}

DWORD WINAPI Worker(LPVOID)
{
    wchar_t exePath[util::kPathCch] = {};
    wchar_t exeDir[util::kPathCch] = {};
    wchar_t logPath[util::kPathCch] = {};
    if (!util::ExePath(exePath, util::kPathCch)
        || !util::DirName(exePath, exeDir, util::kPathCch)) {
        return 0;
    }

    // Only NeedForSpeedHeat.exe gets Heattimizer's attention. Anything else that
    // picks up this proxy (NeedForSpeedHeatTrial.exe ships in the same folder)
    // gets pure forwarding and a note in a separate log, so it can never
    // overwrite the game's own log.
    const bool target = util::EqualsI(util::BaseName(exePath), build::kExeName);
    if (!util::JoinPath(exeDir, target ? kLogName : kForeignLogName, logPath, util::kPathCch)) {
        return 0;
    }
    if (!target) {
        if (log::OpenAppend(logPath)) {
            log::Info("pid=%lu %s: not %s - forwarding only, nothing initialised",
                GetCurrentProcessId(), PathText(exePath).bytes, util::Utf8<>(build::kExeName).bytes);
            log::Close();
        }
        return 0;
    }

    // No log, no patches - ever. Heattimizer.log is the record of everything the
    // mod does; when it cannot be written the mod stays inert.
    if (!log::Open(logPath, true)) {
        return 0;
    }
    Run(exePath, exeDir);
    return 0;  // the log stays open for what later milestones add
}

}  // namespace

void OnProcessAttach(HINSTANCE selfModule)
{
    g_selfModule = selfModule;
    // The thread only starts once DllMain has returned. If it cannot be created
    // the mod stays inert: running Worker() under the loader lock is not an
    // option (MinHook enumerates modules, which deadlocks there).
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
}

void OnProcessDetach(bool terminating)
{
    if (!terminating) {
        InterlockedExchange(&g_stop, 1);
        if (g_worker) {
            // The worker waits in short slices and checks the stop flag.
            for (int i = 0; i < 100 && WaitForSingleObject(g_worker, 100) != WAIT_OBJECT_0; ++i) {
            }
            CloseHandle(g_worker);
            g_worker = nullptr;
        }
        hooking::Shutdown();
    }
    log::Close();
}

}  // namespace ht::app
