#include "patches/cutscene_decode.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "core/log.h"
#include "core/util.h"
#include "patches/splitlock_scan.h"

namespace ht::patches {

namespace {

constexpr size_t kChunkBytes = 16u << 20;  // memory is examined in copies of this size
constexpr size_t kOverlap = 32;            // no instruction is longer than this
constexpr size_t kMaxRegions = 512;
constexpr size_t kMaxCandidates = 64;
constexpr size_t kUnreadableGranularity = 64u << 10;

// Moments, in milliseconds since the call, at which the image is searched.
// The proxy loads about 2.5 s after the game starts, long before its code is
// unpacked, so the search is repeated for a while.
constexpr uint32_t kWakeupsMs[] = {0, 2000, 5000, 10000, 20000, 35000, 55000, 80000,
    110000, 150000, 200000, 260000, 330000};

// Instruction addresses (RVAs) the kernel reported split-lock traps at during
// the session of 2026-12-10. Reference material for the log, nothing more.
constexpr uintptr_t kKernelReportedRvas[] = {0x06cfc041, 0x0b201a02, 0x0c63ca74};

struct Region {
    uint8_t* start;
    size_t size;
};

struct Census {
    splitlock::Candidate items[kMaxCandidates];
    size_t stored = 0;
    size_t total = 0;
    size_t byKind[4] = {};
};

struct Search {
    uintptr_t imageBase = 0;
    size_t imageSize = 0;
    size_t signatureHits = 0;
    uintptr_t signatureSite = 0;
    size_t bytesScanned = 0;
    Census* census = nullptr;  // null: look for the signature only
};

bool IsExecutable(DWORD protect)
{
    switch (protect & 0xff) {
    case PAGE_EXECUTE: case PAGE_EXECUTE_READ: case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return (protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
    default:
        return false;
    }
}

// Memory is only ever read through this: a page whose protection the game is
// changing underneath us makes the call fail instead of crashing the process.
bool ReadMemory(uintptr_t address, void* buffer, size_t size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), buffer,
             size, &got) != FALSE
        && got == size;
}

void Hex(const uint8_t* bytes, size_t count, char (&out)[64])
{
    size_t at = 0;
    out[0] = 0;
    for (size_t i = 0; i < count && i < 15; ++i) {
        const int written = snprintf(out + at, sizeof out - at, "%02X ", bytes[i]);
        if (written < 0 || static_cast<size_t>(written) >= sizeof out - at) {
            break;
        }
        at += static_cast<size_t>(written);
    }
    if (at > 0 && out[at - 1] == ' ') {
        out[at - 1] = 0;
    }
}

int32_t Disp32At(const uint8_t* p)
{
    const uint32_t value = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    return static_cast<int32_t>(value);
}

size_t ExecutableRegions(uintptr_t imageBase, size_t imageSize, Region* out, size_t max)
{
    size_t count = 0;
    const uint8_t* image = reinterpret_cast<const uint8_t*>(imageBase);
    const uint8_t* end = image + imageSize;
    const uint8_t* at = image;
    while (at < end) {
        MEMORY_BASIC_INFORMATION info = {};
        if (VirtualQuery(at, &info, sizeof info) != sizeof info) {
            break;
        }
        const uint8_t* regionEnd = static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
        const uint8_t* clippedEnd = regionEnd < end ? regionEnd : end;
        if (info.State == MEM_COMMIT && IsExecutable(info.Protect) && clippedEnd > at
            && count < max) {
            out[count].start = const_cast<uint8_t*>(at);
            out[count].size = static_cast<size_t>(clippedEnd - at);
            ++count;
        }
        if (regionEnd <= at) {
            break;
        }
        at = regionEnd;
    }
    return count;
}

// Examines one copy of memory. Matches below `logicalStart` belong to the
// previous copy (copies overlap by kOverlap, so no instruction is cut in half).
void Examine(const uint8_t* data, size_t size, uintptr_t address, uintptr_t logicalStart,
    Search& search)
{
    uintptr_t hits[8];
    size_t total = 0;
    const size_t found = splitlock::FindAll(data, size, splitlock::kCutsceneOriginal,
        splitlock::kCutsceneBytes, address, hits, 8, total);
    for (size_t i = 0; i < found; ++i) {
        if (hits[i] < logicalStart) {
            continue;
        }
        if (search.signatureHits == 0) {
            search.signatureSite = hits[i];
        }
        ++search.signatureHits;
    }
    if (!search.census) {
        return;
    }
    splitlock::Candidate candidates[kMaxCandidates];
    size_t censusTotal = 0;
    const size_t count = splitlock::Scan(data, size, address, search.imageBase, search.imageSize,
        candidates, kMaxCandidates, censusTotal);
    for (size_t i = 0; i < count; ++i) {
        if (candidates[i].site < logicalStart) {
            continue;
        }
        ++search.census->total;
        ++search.census->byKind[static_cast<size_t>(candidates[i].kind)];
        if (search.census->stored < kMaxCandidates) {
            search.census->items[search.census->stored++] = candidates[i];
        }
    }
}

// Copies [start, start + size) and examines it. A range the game is re-protecting
// is split, and the readable parts are still examined.
void ScanRange(uintptr_t start, size_t size, uintptr_t logicalStart, uint8_t* buffer,
    Search& search)
{
    if (ReadMemory(start, buffer, size)) {
        search.bytesScanned += size;
        Examine(buffer, size, start, logicalStart, search);
        return;
    }
    if (size > kUnreadableGranularity) {
        const size_t half = size / 2;
        ScanRange(start, half, logicalStart, buffer, search);
        const uintptr_t second = start + half;
        ScanRange(second, size - half, logicalStart > second ? logicalStart : second, buffer,
            search);
    }
    // Otherwise a page is not readable right now; the next attempt looks again.
}

void ScanEverything(const Region* regions, size_t regionCount, uintptr_t imageBase,
    size_t imageSize, uint8_t* buffer, Search& search)
{
    search.imageBase = imageBase;
    search.imageSize = imageSize;
    for (size_t r = 0; r < regionCount; ++r) {
        size_t logical = 0;
        while (logical < regions[r].size) {
            const size_t start = logical > kOverlap ? logical - kOverlap : 0;
            const size_t remaining = regions[r].size - start;
            const size_t want = remaining < kChunkBytes ? remaining : kChunkBytes;
            ScanRange(reinterpret_cast<uintptr_t>(regions[r].start) + start, want,
                reinterpret_cast<uintptr_t>(regions[r].start) + logical, buffer, search);
            logical = start + want;
        }
    }
}

// One pass over all executable memory that lists every split lock in the image,
// and cross-checks the addresses the kernel reported.
void RunCensus(const Region* regions, size_t regionCount, uintptr_t imageBase, size_t imageSize,
    uint8_t* buffer)
{
    Census census;
    Search search;
    search.census = &census;
    ScanEverything(regions, regionCount, imageBase, imageSize, buffer, search);

    log::Info("splitlocks      : %u locked accesses in executable memory whose operand lies "
              "across a cache-line boundary: %u xchg r16, %u xchg r32, %u xchg r64, "
              "%u lock-prefixed",
        static_cast<unsigned>(census.total), static_cast<unsigned>(census.byKind[0]),
        static_cast<unsigned>(census.byKind[1]), static_cast<unsigned>(census.byKind[2]),
        static_cast<unsigned>(census.byKind[3]));
    for (size_t i = 0; i < census.stored; ++i) {
        const splitlock::Candidate& candidate = census.items[i];
        uint8_t bytes[16] = {};
        char text[64] = "?";
        if (ReadMemory(candidate.site, bytes,
                static_cast<size_t>(candidate.length < 15 ? candidate.length : 15))) {
            Hex(bytes, static_cast<size_t>(candidate.length), text);
        }
        log::Info("splitlocks      : [%2u] rva 0x%09llx  %-18s -> rva 0x%09llx, %u bytes   %s",
            static_cast<unsigned>(i + 1), static_cast<unsigned long long>(candidate.site - imageBase),
            splitlock::KindName(candidate.kind),
            static_cast<unsigned long long>(candidate.target - imageBase),
            static_cast<unsigned>(candidate.operandSize), text);
    }
    if (census.total > census.stored) {
        log::Info("splitlocks      : ... and %u more",
            static_cast<unsigned>(census.total - census.stored));
    }

    for (const uintptr_t rva : kKernelReportedRvas) {
        uint8_t bytes[16] = {};
        char text[64] = "unreadable";
        if (ReadMemory(imageBase + rva, bytes, sizeof bytes)) {
            Hex(bytes, sizeof bytes, text);
        }
        bool listed = false;
        for (size_t i = 0; i < census.stored; ++i) {
            listed = listed || census.items[i].site - imageBase == rva;
        }
        log::Info("splitlocks      : the kernel reported a trap at rva 0x%09llx: %s%s",
            static_cast<unsigned long long>(rva), text, listed ? "   (listed above)" : "");
    }
}

bool ApplyAt(uintptr_t site)
{
    uint8_t current[splitlock::kCutsceneBytes] = {};
    if (!ReadMemory(site, current, sizeof current)
        || memcmp(current, splitlock::kCutsceneOriginal, sizeof current) != 0) {
        log::Warn("patch.cutscene  : the instruction changed since it was found - nothing written");
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(site + 1), 1, PAGE_EXECUTE_READWRITE, &old)) {
        log::Error("patch.cutscene  : VirtualProtect failed (error %lu) - nothing written",
            GetLastError());
        return false;
    }
    // One byte, same instruction length: a plain store instead of the exchange.
    *reinterpret_cast<volatile uint8_t*>(site + 1) = splitlock::kCutscenePatched[1];
    const BOOL flushed = FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site),
        sizeof current);
    uint8_t after[splitlock::kCutsceneBytes] = {};
    const bool verified = ReadMemory(site, after, sizeof after)
        && memcmp(after, splitlock::kCutscenePatched, sizeof after) == 0;
    if (!flushed || !verified) {
        *reinterpret_cast<volatile uint8_t*>(site + 1) = splitlock::kCutsceneOriginal[1];
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), sizeof current);
    }
    DWORD ignored = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(site + 1), 1, old, &ignored)) {
        log::Error("patch.cutscene  : the page protection could not be restored - restart the game");
    }
    if (!flushed || !verified) {
        log::Error("patch.cutscene  : the write could not be verified - original byte restored");
    }
    return flushed && verified;
}

}  // namespace

bool MainImage(uintptr_t& base, size_t& size)
{
    const auto* image = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (!image) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    base = reinterpret_cast<uintptr_t>(image);
    size = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool RunCutsceneDecode(uintptr_t imageBase, size_t imageSize, uint32_t deadlineMs,
    uintptr_t expectedRva, bool (*stopping)())
{
    const ULONGLONG started = GetTickCount64();
    util::HeapMemory buffer(kChunkBytes);
    if (!buffer.data) {
        log::Error("patch.cutscene  : out of memory - nothing patched");
        return false;
    }
    Region regions[kMaxRegions];
    const size_t regionCount = ExecutableRegions(imageBase, imageSize, regions, kMaxRegions);
    size_t executableBytes = 0;
    for (size_t i = 0; i < regionCount; ++i) {
        executableBytes += regions[i].size;
    }
    log::Info("scan            : image 0x%llx-0x%llx: %u executable region(s), %u MB",
        static_cast<unsigned long long>(imageBase),
        static_cast<unsigned long long>(imageBase + imageSize),
        static_cast<unsigned>(regionCount), static_cast<unsigned>(executableBytes >> 20));

    Search search;
    for (const uint32_t wake : kWakeupsMs) {
        if (wake > deadlineMs) {
            break;
        }
        while (GetTickCount64() - started < wake) {
            if (stopping && stopping()) {
                log::Info("patch.cutscene  : stopped - nothing patched");
                return false;
            }
            Sleep(100);
        }
        search.signatureHits = 0;
        search.signatureSite = 0;
        search.bytesScanned = 0;
        ScanEverything(regions, regionCount, imageBase, imageSize, static_cast<uint8_t*>(buffer.data),
            search);
        log::Info("scan            : t=%2u s  %u MB searched  signature hits: %u",
            static_cast<unsigned>((GetTickCount64() - started) / 1000),
            static_cast<unsigned>(search.bytesScanned >> 20),
            static_cast<unsigned>(search.signatureHits));
        if (search.signatureHits != 0) {
            break;
        }
    }

    RunCensus(regions, regionCount, imageBase, imageSize, static_cast<uint8_t*>(buffer.data));

    if (search.signatureHits == 0) {
        log::Warn("patch.cutscene  : UNSUPPORTED - signature not found within %u s. Nothing patched",
            static_cast<unsigned>(deadlineMs / 1000));
        return false;
    }
    if (search.signatureHits > 1) {
        log::Warn("patch.cutscene  : UNSUPPORTED - signature found %u times; refusing to guess. "
                  "Nothing patched", static_cast<unsigned>(search.signatureHits));
        return false;
    }

    const uintptr_t site = search.signatureSite;
    const uintptr_t rva = site - imageBase;
    char originalText[64];
    char patchedText[64];
    Hex(splitlock::kCutsceneOriginal, splitlock::kCutsceneBytes, originalText);
    Hex(splitlock::kCutscenePatched, splitlock::kCutsceneBytes, patchedText);
    log::Info("patch.cutscene  : signature %s found once at 0x%llx (rva 0x%llx)", originalText,
        static_cast<unsigned long long>(site), static_cast<unsigned long long>(rva));
    uint8_t instruction[splitlock::kCutsceneBytes] = {};
    if (ReadMemory(site, instruction, sizeof instruction)) {
        const uintptr_t target = site + sizeof instruction + Disp32At(instruction + 3);
        log::Info("patch.cutscene  : xchg ax, [rip+0x%llx]: a locked 2-byte access at rva 0x%llx, "
                  "byte %u of its cache line%s",
            static_cast<unsigned long long>(Disp32At(instruction + 3)),
            static_cast<unsigned long long>(target - imageBase),
            static_cast<unsigned>(target % splitlock::kCacheLine),
            splitlock::Straddles(target, 2) ? " - a split lock" : "");
    }

    if (expectedRva != 0 && rva != expectedRva) {
        log::Warn("patch.cutscene  : UNSUPPORTED - expected rva 0x%llx, found rva 0x%llx. "
                  "Nothing patched", static_cast<unsigned long long>(expectedRva),
            static_cast<unsigned long long>(rva));
        return false;
    }
    if (!ApplyAt(site)) {
        return false;
    }
    log::Info("PATCH CutsceneDecode: APPLIED at 0x%llx (rva 0x%llx): %s -> %s",
        static_cast<unsigned long long>(site), static_cast<unsigned long long>(rva), originalText,
        patchedText);
    log::Info("patch.cutscene  : the exchange is a plain store now; the split lock is gone. "
              "The file on disk is not modified.");
    return true;
}

}  // namespace ht::patches
