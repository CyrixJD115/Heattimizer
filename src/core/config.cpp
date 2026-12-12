#include "core/config.h"

#include <windows.h>

#include "core/util.h"

namespace ht::config {

namespace {

constexpr wchar_t kGeneral[] = L"General";
constexpr wchar_t kPatches[] = L"Patches";
constexpr wchar_t kDiagnostics[] = L"Diagnostics";

// Returns true when the key exists and is non-empty.
bool ReadValue(const wchar_t* path, const wchar_t* section, const wchar_t* key, wchar_t (&out)[96])
{
    out[0] = 0;
    const DWORD length = GetPrivateProfileStringW(section, key, L"", out, 96, path);
    return length > 0 && length < 96;
}

bool ParseBool(const wchar_t* text, bool fallback, bool& understood)
{
    static const wchar_t* const kTrue[] = {L"1", L"true", L"yes", L"on"};
    static const wchar_t* const kFalse[] = {L"0", L"false", L"no", L"off"};
    for (const wchar_t* candidate : kTrue) {
        if (util::EqualsI(text, candidate)) {
            understood = true;
            return true;
        }
    }
    for (const wchar_t* candidate : kFalse) {
        if (util::EqualsI(text, candidate)) {
            understood = true;
            return false;
        }
    }
    understood = false;
    return fallback;
}

bool ReadBool(const wchar_t* path, const wchar_t* section, const wchar_t* key, bool fallback)
{
    wchar_t value[96];
    if (!ReadValue(path, section, key, value)) {
        return fallback;
    }
    bool understood = false;
    const bool result = ParseBool(value, fallback, understood);
    if (!understood) {
        log::Warn("config: [%s] %s = '%s' is not a yes/no value - using %u",
            util::Utf8<>(section).bytes, util::Utf8<>(key).bytes,
            util::Utf8<>(value).bytes, fallback ? 1u : 0u);
    }
    return result;
}

}  // namespace

const char* ToString(HashMode mode)
{
    switch (mode) {
    case HashMode::Fingerprint: return "fingerprint";
    case HashMode::Full: return "full";
    case HashMode::Off: return "off";
    }
    return "?";
}

bool Load(const wchar_t* path, Config& cfg)
{
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }

    cfg.enabled = ReadBool(path, kGeneral, L"Enabled", cfg.enabled);

    wchar_t value[96];
    if (ReadValue(path, kGeneral, L"LogLevel", value)) {
        log::Level level;
        if (log::ParseLevel(value, level)) {
            cfg.logLevel = level;
        } else {
            log::Warn("config: [General] LogLevel = '%s' is not trace/debug/info/warn/error/off "
                      "- using %s", util::Utf8<>(value).bytes, log::LevelName(cfg.logLevel));
        }
    }

    if (ReadValue(path, kGeneral, L"BuildHash", value)) {
        if (util::EqualsI(value, L"fingerprint") || util::EqualsI(value, L"on") || util::EqualsI(value, L"1")) {
            cfg.hashMode = HashMode::Fingerprint;
        } else if (util::EqualsI(value, L"full")) {
            cfg.hashMode = HashMode::Full;
        } else if (util::EqualsI(value, L"off") || util::EqualsI(value, L"none") || util::EqualsI(value, L"0")) {
            cfg.hashMode = HashMode::Off;
        } else {
            log::Warn("config: [General] BuildHash = '%s' is not fingerprint/full/off - using %s",
                util::Utf8<>(value).bytes, ToString(cfg.hashMode));
        }
    }

    if (ReadValue(path, kDiagnostics, L"ProfileSeconds", value)) {
        int seconds = 0;
        bool digits = true;
        for (const wchar_t* p = value; *p; ++p) {
            digits = digits && *p >= L'0' && *p <= L'9';
            if (digits && seconds <= 3600) {
                seconds = seconds * 10 + (*p - L'0');
            }
        }
        if (digits) {
            cfg.profileSeconds = seconds;
        } else {
            log::Warn("config: [Diagnostics] ProfileSeconds = '%s' is not a number of seconds - "
                      "using %d", util::Utf8<>(value).bytes, cfg.profileSeconds);
        }
    }

    if (ReadValue(path, kDiagnostics, L"ProfileMode", value)) {
        if (util::EqualsI(value, L"cpu")) {
            cfg.profileUniform = false;
        } else if (util::EqualsI(value, L"uniform")) {
            cfg.profileUniform = true;
        } else {
            log::Warn("config: [Diagnostics] ProfileMode = '%s' is not cpu/uniform - using %s",
                util::Utf8<>(value).bytes, cfg.profileUniform ? "uniform" : "cpu");
        }
    }

    cfg.cutsceneDecode = ReadBool(path, kPatches, L"CutsceneDecode", cfg.cutsceneDecode);
    cfg.cpuThreads = ReadBool(path, kPatches, L"CpuThreads", cfg.cpuThreads);
    cfg.devConsole = ReadBool(path, kPatches, L"DevConsole", cfg.devConsole);
    cfg.dlss = ReadBool(path, kPatches, L"Dlss", cfg.dlss);
    return true;
}

}  // namespace ht::config
