// Build detection: identifies the NeedForSpeedHeat.exe on disk without ever
// executing or modifying it.
#pragma once
#include <cstdint>

#include "core/config.h"
#include "core/sha256.h"

namespace ht::build {

// The one build Heattimizer is validated against: Need for Speed Heat (Steam).
constexpr wchar_t kExeName[] = L"NeedForSpeedHeat.exe";
constexpr uint32_t kFileVersion[4] = {1, 0, 60, 7040};
constexpr wchar_t kSteamAppId[] = L"1222680";
constexpr wchar_t kSteamBuildId[] = L"10351341";

// sha256(size || first 64 KiB || last 64 KiB) of that build's exe. Cheap enough
// to compute at every launch, unlike a hash of the whole 336 MB file.
//
// Measured on the Steam build (appid 1222680, buildid 10351341):
//   size          336545280 bytes
//   PE timestamp  0x614c9192 (2021-09-23 14:39:14 UTC)
//   sha256        573f91d6984b5dcfbbeacc7ef92ca2d89b46a76b328d71411747b17cd187106c
// (tests/run_wine_tests.sh --inspect <exe> re-derives all of the above read-only.)
constexpr char kFingerprint[] = "8d8333922450d6cc494a8613c4ff8875f40df0817acb06a9ab8c250f50fbff87";

struct Info {
    uint64_t size = 0;

    // PE headers, straight from the file.
    uint16_t machine = 0;
    int sectionCount = 0;
    uint32_t peTimeStamp = 0;
    uint32_t entryPointRva = 0;
    uint32_t sizeOfImage = 0;

    bool hasVersion = false;
    uint32_t version[4] = {0, 0, 0, 0};

    bool hasSteamBuildId = false;
    wchar_t steamBuildId[32] = {};

    bool hasFingerprint = false;
    char fingerprint[sha256::kHexSize] = {};

    bool hasSha256 = false;
    char sha256[sha256::kHexSize] = {};
};

enum class Verdict { Known, Unknown, Unverified };

// Reads the exe from disk and fills `info` according to `hashMode`, logging
// every finding as "build.*" lines. `exeDir` (the exe's own directory) is used
// to locate the Steam appmanifest; pass nullptr to skip that. Returns false
// only when the file cannot be read at all.
bool Inspect(const wchar_t* exePath, const wchar_t* exeDir, config::HashMode hashMode, Info& info);

// Compares `info` against the validated build and logs a "build.verdict" line.
Verdict Classify(const Info& info);

// "File version" from a PE's VERSIONINFO resource; false when absent.
bool ReadFileVersion(const wchar_t* path, uint32_t (&out)[4]);

// SHA-256 of a whole file, streamed in 1 MiB chunks.
bool ComputeFileSha256(const wchar_t* path, char (&out)[sha256::kHexSize]);

}  // namespace ht::build
