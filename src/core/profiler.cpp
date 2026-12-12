#include "core/profiler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <tlhelp32.h>

#include "core/log.h"
#include "core/util.h"
#include "patches/splitlock_scan.h"

namespace ht::profile {

namespace {

constexpr unsigned kReportSeconds = 30;
constexpr size_t kMaxThreads = 256;
constexpr size_t kTableBits = 14;  // 16384 distinct addresses per report period
constexpr size_t kTableSize = static_cast<size_t>(1) << kTableBits;
constexpr size_t kProbeLimit = 64;
constexpr size_t kTopLocks = 16;
constexpr size_t kTopCode = 20;
constexpr size_t kTopRegions = 12;
constexpr size_t kTopThreads = 10;
constexpr size_t kMaxGroups = 48;
constexpr uintptr_t kRegionBytes = 256;  // a loop and its neighbourhood
constexpr size_t kLookBack = 15;  // no x86 instruction is longer

struct Thread {
    DWORD id = 0;
    HANDLE handle = nullptr;
    WCHAR name[32] = {};
    uint64_t cpuTotal = 0;   // kernel + user time at the last refresh, 100 ns
    uint64_t cpuPeriod = 0;  // used during the current report period, 100 ns
    uint64_t weight = 0;     // used during the last second: its share of samples
    int64_t credit = 0;      // stride scheduling of the samples (Mode::Cpu)
    uint32_t samples = 0;    // samples taken during the current report period
};

struct Range {
    uintptr_t base = 0;
    size_t size = 0;
};

// One row per instruction address. Always created zeroed (the table is memset
// at the start of every report period), hence no initializers: an all-zero row
// is a free slot.
//
// A suspended thread reports the address of the instruction it will execute
// next. So time spent inside an instruction shows up at the address right
// after it (`after`), unless the thread was stopped while the kernel handled a
// fault raised by that very instruction (`length`): a split lock does that.
struct Entry {
    uintptr_t rip;
    uintptr_t target;
    uint64_t threads;  // bit (thread id % 64) for every thread seen here
    uint8_t before[16];  // the 16 bytes ahead of the locked instruction
    uint8_t bytes[16];
    uint32_t count;
    DWORD tid;         // thread of the last sample
    uint8_t length;    // a locked instruction starts at rip: its length
    uint8_t after;     // a locked instruction of this length ends right at rip
    uint8_t operandSize;
    uint8_t straddles;
    uint8_t kind;
};

struct State {
    Mode mode = Mode::Cpu;
    Entry* table = nullptr;
    Range image;
    Range system[2];  // ntdll and win32u: a thread stopped there is in a system call
    Thread threads[kMaxThreads];
    size_t threadCount = 0;
    size_t cursor = 0;
    DWORD ownThread = 0;
    uint32_t samples = 0;
    uint32_t inGame = 0;
    uint32_t inSystem = 0;
    uint32_t overflow = 0;
    uint64_t totalWeight = 0;  // sum of the threads' weights
    bool started = false;      // the first thread list has been taken
};

bool InRange(uintptr_t address, const Range& range)
{
    return range.size != 0 && address >= range.base && address - range.base < range.size;
}

bool RangeOf(HMODULE module, Range& range)
{
    if (!module) {
        return false;
    }
    const auto* image = reinterpret_cast<const uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    range.base = reinterpret_cast<uintptr_t>(image);
    range.size = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool ReadMemory(uintptr_t address, void* buffer, size_t size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), buffer,
             size, &got) != FALSE
        && got == size;
}

// Kernel + user time of a thread, in 100 ns units; 0 when it cannot be read.
uint64_t CpuTime(HANDLE handle)
{
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(handle, &created, &exited, &kernel, &user)) {
        return 0;
    }
    const auto ticks = [](const FILETIME& t) {
        return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    return ticks(kernel) + ticks(user);
}

void NameThread(HANDLE handle, Thread& thread)
{
    using GetThreadDescriptionFn = HRESULT (WINAPI*)(HANDLE, PWSTR*);
    const auto getThreadDescription = util::Proc<GetThreadDescriptionFn>(
        GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription");
    if (!getThreadDescription) {
        return;
    }
    PWSTR text = nullptr;
    if (FAILED(getThreadDescription(handle, &text)) || !text) {
        return;
    }
    size_t length = 0;
    for (; length < 31 && text[length]; ++length) {
        thread.name[length] = text[length];
    }
    thread.name[length] = 0;
    LocalFree(text);
}

// Rebuilds the thread list; threads come and go while the game runs.
// Re-lists the threads and adds up their CPU time. `reweigh`: also take the
// CPU time since the last refresh as the threads' sampling weights (only for
// the once-a-second refresh, whose interval is long enough to mean something).
void RefreshThreads(State& state, bool reweigh)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }
    const DWORD process = GetCurrentProcessId();
    Thread fresh[kMaxThreads];
    size_t count = 0;
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof entry;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        const DWORD id = entry.th32ThreadID;
        if (entry.th32OwnerProcessID != process || id == state.ownThread || count >= kMaxThreads) {
            continue;
        }
        Thread thread = {};
        thread.id = id;
        for (size_t i = 0; i < state.threadCount && !thread.handle; ++i) {
            if (state.threads[i].id == id) {
                thread = state.threads[i];
            }
        }
        if (!thread.handle) {
            thread.handle = OpenThread(
                THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION,
                FALSE, id);
            if (!thread.handle) {
                continue;
            }
            NameThread(thread.handle, thread);
            // Threads there at the start count from now; threads born later
            // count from their creation, all of which lies in the last second.
            thread.cpuTotal = state.started ? 0 : CpuTime(thread.handle);
        }
        const uint64_t now = CpuTime(thread.handle);
        const uint64_t used = now > thread.cpuTotal ? now - thread.cpuTotal : 0;
        thread.cpuTotal = now;
        thread.cpuPeriod += used;
        if (reweigh) {
            thread.weight = used;
        }
        fresh[count++] = thread;
    }
    CloseHandle(snapshot);

    for (size_t i = 0; i < state.threadCount; ++i) {
        bool kept = false;
        for (size_t k = 0; k < count && !kept; ++k) {
            kept = fresh[k].id == state.threads[i].id;
        }
        if (!kept) {
            CloseHandle(state.threads[i].handle);
        }
    }
    memcpy(state.threads, fresh, count * sizeof(Thread));
    state.threadCount = count;
    state.started = true;
    state.totalWeight = 0;
    for (size_t i = 0; i < count; ++i) {
        state.totalWeight += state.threads[i].weight;
    }
}

// The thread for the next sample. Mode::Cpu is stride scheduling: every thread
// earns credit at the rate it used the CPU in the last second, and the one
// with the most credit is sampled and pays for it. nullptr: nobody is busy.
Thread* NextThread(State& state)
{
    if (state.threadCount == 0) {
        return nullptr;
    }
    if (state.mode == Mode::Uniform) {
        return &state.threads[state.cursor++ % state.threadCount];
    }
    if (state.totalWeight == 0) {
        return nullptr;
    }
    Thread* best = nullptr;
    for (size_t i = 0; i < state.threadCount; ++i) {
        Thread& thread = state.threads[i];
        thread.credit += static_cast<int64_t>(thread.weight);
        if (thread.weight > 0 && (!best || thread.credit > best->credit)) {
            best = &thread;
        }
    }
    if (best) {
        best->credit -= static_cast<int64_t>(state.totalWeight);
    }
    return best;
}

Entry* FindEntry(State& state, uintptr_t rip)
{
    size_t slot = static_cast<size_t>((rip * 0x9e3779b97f4a7c15ull) >> (64 - kTableBits));
    for (size_t probe = 0; probe < kProbeLimit; ++probe) {
        Entry& entry = state.table[slot];
        if (entry.rip == rip) {
            return &entry;
        }
        if (entry.rip == 0) {
            entry.rip = rip;
            return &entry;
        }
        slot = (slot + 1) & (kTableSize - 1);
    }
    return nullptr;
}

void StoreLock(Entry& entry, const uint8_t* instruction, const splitlock::Lock& lock, uint8_t at,
    uint8_t after)
{
    memcpy(entry.before, instruction - 16, sizeof entry.before);
    memcpy(entry.bytes, instruction, sizeof entry.bytes);
    entry.length = at;
    entry.after = after;
    entry.operandSize = static_cast<uint8_t>(lock.operandSize);
    entry.straddles = splitlock::Straddles(lock.target, lock.operandSize) ? 1 : 0;
    entry.kind = static_cast<uint8_t>(lock.kind);
    entry.target = lock.target;
}

// Decodes the instruction at `rip`, and, when that is not a locked one, looks
// for a locked instruction that ends right at `rip`.
void Decode(Entry& entry, uintptr_t rip, const uint64_t (&registers)[16])
{
    uint8_t window[48] = {};  // 32 bytes before rip, 16 from rip
    if (!ReadMemory(rip - 32, window, sizeof window)) {
        return;
    }
    memcpy(entry.before, window + 16, sizeof entry.before);
    memcpy(entry.bytes, window + 32, sizeof entry.bytes);
    splitlock::Lock lock;
    if (splitlock::DecodeLock(window + 32, 16, rip, registers, lock)) {
        StoreLock(entry, window + 32, lock,
            static_cast<uint8_t>(lock.length < 16 ? lock.length : 15), 0);
        return;
    }
    for (size_t back = 1; back <= kLookBack; ++back) {
        if (splitlock::DecodeLock(window + 32 - back, 16 + back, rip - back, registers, lock)
            && lock.length == static_cast<int>(back)) {
            StoreLock(entry, window + 32 - back, lock, 0, static_cast<uint8_t>(back));
            return;
        }
    }
}

void Sample(State& state, Thread& thread)
{
    if (SuspendThread(thread.handle) == static_cast<DWORD>(-1)) {
        return;
    }
    // Nothing that blocks or allocates may happen until the thread runs again.
    CONTEXT context = {};
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    const BOOL read = GetThreadContext(thread.handle, &context);
    ResumeThread(thread.handle);
    if (!read || context.Rip == 0) {
        return;
    }

    ++state.samples;
    ++thread.samples;
    const uintptr_t rip = context.Rip;
    if (!InRange(rip, state.image)) {
        if (InRange(rip, state.system[0]) || InRange(rip, state.system[1])) {
            ++state.inSystem;
        }
        return;  // another DLL: counted as "other" by subtraction
    }
    ++state.inGame;
    Entry* entry = FindEntry(state, rip);
    if (!entry) {
        ++state.overflow;
        return;
    }
    ++entry->count;
    entry->tid = thread.id;
    entry->threads |= 1ull << (thread.id % 64);

    // Decode once per address, with the registers of this first sample. For an
    // operand addressed through a register they already reflect the instruction
    // when it is the one before `rip`, so such an address is approximate.
    if (entry->count == 1) {
        const uint64_t registers[16] = {context.Rax, context.Rcx, context.Rdx, context.Rbx,
            context.Rsp, context.Rbp, context.Rsi, context.Rdi, context.R8, context.R9,
            context.R10, context.R11, context.R12, context.R13, context.R14, context.R15};
        Decode(*entry, rip, registers);
    }
}

void HexBytes(const uint8_t* bytes, size_t count, char (&out)[96])
{
    size_t at = 0;
    out[0] = 0;
    for (size_t i = 0; i < count && i < 16; ++i) {
        const int written = snprintf(out + at, sizeof out - at, "%02X ", bytes[i]);
        if (written < 0 || static_cast<size_t>(written) >= sizeof out - at) {
            break;
        }
        at += static_cast<size_t>(written);
    }
    if (at > 0) {
        out[at - 1] = 0;
    }
}

// The kernel's setting, read through Wine's Z: drive. It decides how expensive
// a split lock is on this machine, which is what the report is about. -1 when
// it cannot be read (not Linux, no Z: drive).
int KernelSplitLockMitigate()
{
    HANDLE file = CreateFileW(L"Z:\\proc\\sys\\kernel\\split_lock_mitigate", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return -1;
    }
    char text[8] = {};
    DWORD got = 0;
    const BOOL read = ReadFile(file, text, sizeof text - 1, &got, nullptr);
    CloseHandle(file);
    return read && got > 0 && text[0] >= '0' && text[0] <= '9' ? text[0] - '0' : -1;
}

unsigned Popcount(uint64_t value)
{
    unsigned bits = 0;
    while (value) {
        bits += static_cast<unsigned>(value & 1);
        value >>= 1;
    }
    return bits;
}

// On a split-lock instruction when the thread was stopped.
bool OnSplitLock(const Entry& entry)
{
    return entry.length != 0 && entry.straddles != 0;
}

// Right behind one: the locked instruction had just run.
bool AfterSplitLock(const Entry& entry)
{
    return entry.length == 0 && entry.after != 0 && entry.straddles != 0;
}

bool IsSplitLock(const Entry& entry)
{
    return OnSplitLock(entry) || AfterSplitLock(entry);
}

// Keeps the `kSize` entries with the highest count that pass `qualify`.
template <size_t kSize, typename Qualify>
void SelectTop(const State& state, const Entry* (&top)[kSize], Qualify qualify)
{
    for (size_t i = 0; i < kTableSize; ++i) {
        const Entry& entry = state.table[i];
        if (entry.rip == 0 || !qualify(entry)) {
            continue;
        }
        for (size_t k = 0; k < kSize; ++k) {
            if (!top[k] || top[k]->count < entry.count) {
                for (size_t move = kSize - 1; move > k; --move) {
                    top[move] = top[move - 1];
                }
                top[k] = &entry;
                break;
            }
        }
    }
}

// "Job7" -> "Job*": threads of one pool are summed under one name.
void GroupName(const WCHAR* name, DWORD tid, char (&out)[40])
{
    if (!name[0]) {
        snprintf(out, sizeof out, "(unnamed)");
        return;
    }
    snprintf(out, sizeof out, "%s", util::Utf8<>(name).bytes);
    size_t length = strlen(out);
    size_t end = length;
    while (end > 0 && out[end - 1] >= '0' && out[end - 1] <= '9') {
        --end;
    }
    if (end > 0 && end < length && end + 1 < sizeof out) {
        out[end] = '*';
        out[end + 1] = 0;
    }
    (void)tid;
}

// Cores used, with two decimals, from 100 ns units over `seconds`.
void Cores(uint64_t cpu, unsigned seconds, char (&out)[16])
{
    const uint64_t hundredths = seconds ? cpu / (static_cast<uint64_t>(seconds) * 100000ull) : 0;
    snprintf(out, sizeof out, "%llu.%02llu", static_cast<unsigned long long>(hundredths / 100),
        static_cast<unsigned long long>(hundredths % 100));
}

void ReportThreads(State& state, unsigned seconds)
{
    struct Group {
        char name[40];
        uint64_t cpu;
        unsigned threads;
    };
    Group groups[kMaxGroups] = {};
    size_t groupCount = 0;
    uint64_t total = 0;
    for (size_t i = 0; i < state.threadCount; ++i) {
        const Thread& thread = state.threads[i];
        total += thread.cpuPeriod;
        char name[40];
        GroupName(thread.name, thread.id, name);
        size_t g = 0;
        while (g < groupCount && strcmp(groups[g].name, name) != 0) {
            ++g;
        }
        if (g == groupCount) {
            if (groupCount == kMaxGroups) {
                g = kMaxGroups - 1;  // the last row collects the rest
                snprintf(groups[g].name, sizeof groups[g].name, "(others)");
            } else {
                snprintf(groups[g].name, sizeof groups[g].name, "%s", name);
                ++groupCount;
            }
        }
        groups[g].cpu += thread.cpuPeriod;
        ++groups[g].threads;
    }
    SYSTEM_INFO info = {};
    GetSystemInfo(&info);
    char cores[16];
    Cores(total, seconds, cores);
    log::Info("profile         : CPU time, last %u s: the process kept %s of %lu logical CPUs "
              "busy (%u threads)",
        seconds, cores, static_cast<unsigned long>(info.dwNumberOfProcessors),
        static_cast<unsigned>(state.threadCount));
    // Groups, busiest first (a selection sort over at most kMaxGroups rows).
    for (size_t k = 0; k < groupCount; ++k) {
        size_t best = k;
        for (size_t i = k + 1; i < groupCount; ++i) {
            if (groups[i].cpu > groups[best].cpu) {
                best = i;
            }
        }
        const Group swap = groups[k];
        groups[k] = groups[best];
        groups[best] = swap;
        if (groups[k].cpu * 100 < static_cast<uint64_t>(seconds) * 10000000ull) {
            break;  // below 0.01 core
        }
        Cores(groups[k].cpu, seconds, cores);
        log::Info("profile         :   %-20s %6s cores  %3u thread(s)", groups[k].name, cores,
            groups[k].threads);
    }
    // The busiest single threads, with how many samples each got.
    const Thread* top[kTopThreads] = {};
    for (size_t i = 0; i < state.threadCount; ++i) {
        const Thread& thread = state.threads[i];
        for (size_t k = 0; k < kTopThreads; ++k) {
            if (!top[k] || top[k]->cpuPeriod < thread.cpuPeriod) {
                for (size_t move = kTopThreads - 1; move > k; --move) {
                    top[move] = top[move - 1];
                }
                top[k] = &thread;
                break;
            }
        }
    }
    for (size_t k = 0; k < kTopThreads && top[k] && top[k]->cpuPeriod > 0; ++k) {
        char name[96];
        if (top[k]->name[0]) {
            snprintf(name, sizeof name, "%s", util::Utf8<>(top[k]->name).bytes);
        } else {
            snprintf(name, sizeof name, "tid %lu", static_cast<unsigned long>(top[k]->id));
        }
        Cores(top[k]->cpuPeriod, seconds, cores);
        log::Info("profile         :   thread %-20s %6s cores  %6u samples", name, cores,
            top[k]->samples);
    }
}

// Samples summed per 256-byte block of game code: a hot loop is one line here
// even when its time is spread over many instructions.
void ReportRegions(State& state, const auto& permille)
{
    struct Block {
        uintptr_t start;
        uint32_t count;
        uint32_t addresses;
    };
    util::HeapMemory memory(kTableSize * sizeof(Block));
    if (!memory.data) {
        return;
    }
    Block* blocks = static_cast<Block*>(memory.data);
    size_t n = 0;
    for (size_t i = 0; i < kTableSize; ++i) {
        const Entry& entry = state.table[i];
        if (entry.rip != 0 && entry.count > 0) {
            blocks[n++] = Block{entry.rip & ~(kRegionBytes - 1), entry.count, 1};
        }
    }
    qsort(blocks, n, sizeof(Block), [](const void* a, const void* b) {
        const uintptr_t x = static_cast<const Block*>(a)->start;
        const uintptr_t y = static_cast<const Block*>(b)->start;
        return x < y ? -1 : x > y ? 1 : 0;
    });
    size_t merged = 0;
    for (size_t i = 0; i < n; ++i) {
        if (merged > 0 && blocks[merged - 1].start == blocks[i].start) {
            blocks[merged - 1].count += blocks[i].count;
            blocks[merged - 1].addresses += 1;
        } else {
            blocks[merged++] = blocks[i];
        }
    }
    if (merged == 0) {
        return;
    }
    log::Info("profile         : hottest regions of game code (%u-byte blocks):",
        static_cast<unsigned>(kRegionBytes));
    for (size_t k = 0; k < kTopRegions && k < merged; ++k) {
        size_t best = k;
        for (size_t i = k + 1; i < merged; ++i) {
            if (blocks[i].count > blocks[best].count) {
                best = i;
            }
        }
        const Block swap = blocks[k];
        blocks[k] = blocks[best];
        blocks[best] = swap;
        log::Info("profile         : [%2u] %5u.%u%% %7ux  rva 0x%09llx-0x%09llx  %u address(es)",
            static_cast<unsigned>(k + 1), permille(blocks[k].count) / 10,
            permille(blocks[k].count) % 10, blocks[k].count,
            static_cast<unsigned long long>(blocks[k].start - state.image.base),
            static_cast<unsigned long long>(blocks[k].start - state.image.base + kRegionBytes),
            blocks[k].addresses);
    }
}

void Report(State& state, unsigned seconds)
{
    const uint64_t samples = state.samples ? state.samples : 1;
    const auto permille = [samples](uint64_t count) {
        return static_cast<unsigned>(count * 1000ull / samples);
    };
    const uint32_t inOther = state.samples - state.inGame - state.inSystem;
    char mitigate[24];
    const int setting = KernelSplitLockMitigate();
    if (setting < 0) {
        snprintf(mitigate, sizeof mitigate, "unknown");
    } else {
        snprintf(mitigate, sizeof mitigate, "%d", setting);
    }
    log::Info("profile         : last %u s: %u samples - in game code %u.%u%%, in a system call "
              "%u.%u%%, in other DLLs %u.%u%%, beyond the table %u, kernel split_lock_mitigate=%s",
        seconds, state.samples, permille(state.inGame) / 10, permille(state.inGame) % 10,
        permille(state.inSystem) / 10, permille(state.inSystem) % 10, permille(inOther) / 10,
        permille(inOther) % 10, state.overflow, mitigate);
    ReportThreads(state, seconds);

    const auto describeThread = [&state](DWORD tid, char (&out)[96]) {
        for (size_t i = 0; i < state.threadCount; ++i) {
            if (state.threads[i].id == tid && state.threads[i].name[0]) {
                snprintf(out, sizeof out, "%s", util::Utf8<>(state.threads[i].name).bytes);
                return;
            }
        }
        snprintf(out, sizeof out, "tid %lu", static_cast<unsigned long>(tid));
    };
    const auto describeTarget = [&state](const Entry& entry, char (&out)[96]) {
        if (InRange(entry.target, state.image)) {
            snprintf(out, sizeof out, "%srva 0x%09llx", entry.after ? "~" : "",
                static_cast<unsigned long long>(entry.target - state.image.base));
        } else {
            snprintf(out, sizeof out, "%sheap 0x%llx", entry.after ? "~" : "",
                static_cast<unsigned long long>(entry.target));
        }
    };

    uint64_t lockSamples = 0;
    unsigned lockSites = 0;
    for (size_t i = 0; i < kTableSize; ++i) {
        if (state.table[i].rip != 0 && IsSplitLock(state.table[i])) {
            ++lockSites;
            lockSamples += state.table[i].count;
        }
    }
    if (lockSites == 0) {
        log::Info("profile         : no thread was stopped at or right after a split-lock instruction");
    } else {
        log::Info("profile         : split locks, by how often a thread was stopped at them or "
                  "right after them: %u.%u%% of all samples, %u address(es)",
            permille(lockSamples) / 10, permille(lockSamples) % 10, lockSites);
        const Entry* locks[kTopLocks] = {};
        SelectTop(state, locks, IsSplitLock);
        for (size_t k = 0; k < kTopLocks && locks[k]; ++k) {
            const Entry& entry = *locks[k];
            const uintptr_t site = entry.after ? entry.rip - entry.after : entry.rip;
            char target[96];
            char thread[96];
            describeTarget(entry, target);
            describeThread(entry.tid, thread);
            log::Info("profile         : [%2u] %5u.%u%% %7ux  rva 0x%09llx  %-16s -> %s, %u bytes, "
                      "%s  ~%u thread(s), %s",
                static_cast<unsigned>(k + 1), permille(entry.count) / 10,
                permille(entry.count) % 10, entry.count,
                static_cast<unsigned long long>(site - state.image.base),
                splitlock::KindName(static_cast<splitlock::Kind>(entry.kind)), target,
                entry.operandSize, entry.length ? "stopped in it" : "stopped after it",
                Popcount(entry.threads), thread);
            char bytes[96];
            HexBytes(entry.before, 16, bytes);
            log::Info("profile         :        before  %s", bytes);
            HexBytes(entry.bytes, entry.length ? entry.length : entry.after, bytes);
            log::Info("profile         :        lock    %s", bytes);
        }
    }

    const Entry* hot[kTopCode] = {};
    SelectTop(state, hot, [](const Entry& entry) { return !IsSplitLock(entry); });
    log::Info("profile         : hottest game code that is not a split lock:");
    for (size_t k = 0; k < kTopCode && hot[k]; ++k) {
        const Entry& entry = *hot[k];
        char thread[96];
        describeThread(entry.tid, thread);
        char bytes[96];
        HexBytes(entry.bytes, 8, bytes);
        log::Info("profile         : [%2u] %5u.%u%% %7ux  rva 0x%09llx  %s%s  %s",
            static_cast<unsigned>(k + 1), permille(entry.count) / 10, permille(entry.count) % 10,
            entry.count, static_cast<unsigned long long>(entry.rip - state.image.base), bytes,
            entry.after ? "  (stopped right after a locked access, aligned)" : "", thread);
        // The code around it, for disassembly: 16 bytes before rip, 16 from rip.
        char before[96];
        HexBytes(entry.before, 16, before);
        HexBytes(entry.bytes, 16, bytes);
        log::Info("profile         :        %s | %s", before, bytes);
    }
    ReportRegions(state, permille);
    for (size_t i = 0; i < state.threadCount; ++i) {
        state.threads[i].cpuPeriod = 0;
        state.threads[i].samples = 0;
    }

    memset(state.table, 0, kTableSize * sizeof(Entry));
    state.samples = state.inGame = state.inSystem = state.overflow = 0;
}

}  // namespace

const char* ToString(Mode mode)
{
    return mode == Mode::Uniform ? "uniform" : "cpu";
}

bool Run(uintptr_t imageBase, size_t imageSize, int durationSeconds, Mode mode,
    bool (*stopping)())
{
    if (durationSeconds <= 0) {
        return true;
    }
    util::HeapMemory table(kTableSize * sizeof(Entry));
    util::HeapMemory stateMemory(sizeof(State));
    if (!table.data || !stateMemory.data) {
        log::Error("profile         : out of memory - no profile");
        return false;
    }
    memset(table.data, 0, kTableSize * sizeof(Entry));
    memset(stateMemory.data, 0, sizeof(State));
    State& state = *static_cast<State*>(stateMemory.data);
    state.mode = mode;
    state.table = static_cast<Entry*>(table.data);
    state.image = Range{imageBase, imageSize};
    RangeOf(GetModuleHandleW(L"ntdll.dll"), state.system[0]);
    RangeOf(GetModuleHandleW(L"win32u.dll"), state.system[1]);
    state.ownThread = GetCurrentThreadId();

    if (mode == Mode::Cpu) {
        log::Info("profile         : sampling for %d s, mode cpu: about once per millisecond one "
                  "thread is suspended, its instruction pointer recorded, and it is resumed; "
                  "threads are picked in proportion to the CPU time they used in the last "
                  "second. Nothing is patched.",
            durationSeconds);
    } else {
        log::Info("profile         : sampling for %d s, mode uniform: one other thread is "
                  "suspended per millisecond, its instruction pointer recorded, and it is "
                  "resumed. Nothing is patched.",
            durationSeconds);
    }
    const unsigned reportEvery = durationSeconds < static_cast<int>(kReportSeconds)
        ? static_cast<unsigned>(durationSeconds)
        : kReportSeconds;
    const ULONGLONG started = GetTickCount64();
    ULONGLONG periodStart = started;
    ULONGLONG nextRefresh = 0;
    ULONGLONG nextReport = started + static_cast<ULONGLONG>(reportEvery) * 1000ull;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now - started >= static_cast<ULONGLONG>(durationSeconds) * 1000ull
            || (stopping && stopping())) {
            RefreshThreads(state, false);  // CPU time up to this moment
            Report(state, static_cast<unsigned>((now - periodStart + 500) / 1000));
            break;
        }
        if (now >= nextRefresh) {
            RefreshThreads(state, true);
            nextRefresh = now + 1000;
        }
        if (now >= nextReport) {
            RefreshThreads(state, false);
            Report(state, reportEvery);
            periodStart = now;
            nextReport = now + static_cast<ULONGLONG>(kReportSeconds) * 1000ull;
        }
        if (Thread* thread = NextThread(state)) {
            Sample(state, *thread);
        }
        Sleep(1);
    }
    for (size_t i = 0; i < state.threadCount; ++i) {
        CloseHandle(state.threads[i].handle);
    }
    return true;
}

}  // namespace ht::profile
