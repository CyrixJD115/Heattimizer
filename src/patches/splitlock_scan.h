// Detection of split locks in x86-64 code.
//
// A split lock is a locked (atomic) access to an operand that straddles a
// 64-byte cache-line boundary. The CPU has to lock the memory bus for it, and
// on Linux every single one also raises an exception the kernel handles (and
// throttles, unless kernel.split_lock_mitigate=0).
//
// This part is pure: it works on a copy of memory, so it can be unit-tested.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ht::splitlock {

constexpr size_t kCacheLine = 64;

enum class Kind : uint8_t { Xchg16, Xchg32, Xchg64, Locked };

struct Candidate {
    uintptr_t site = 0;       // first byte of the instruction
    int length = 0;           // bytes from `site` up to and including disp32
    uintptr_t target = 0;     // effective address of the memory operand
    int operandSize = 0;      // bytes the instruction accesses
    Kind kind = Kind::Locked;
};

// True when [target, target + size) crosses a cache-line boundary.
inline bool Straddles(uintptr_t target, int size)
{
    return target % kCacheLine + static_cast<size_t>(size) > kCacheLine;
}

const char* KindName(Kind kind);
// The validated instruction of the cutscene / video decode path of Need for
// Speed Heat 1.0.60.7040, and its replacement:
//     66 87 05 dd dd dd dd   xchg ax, [rip+disp32]  implicit lock, split lock
//     66 89 05 dd dd dd dd   mov [rip+disp32], ax   plain store
constexpr uint8_t kCutsceneOriginal[7] = {0x66, 0x87, 0x05, 0x5d, 0x99, 0x29, 0x02};
constexpr uint8_t kCutscenePatched[7] = {0x66, 0x89, 0x05, 0x5d, 0x99, 0x29, 0x02};
constexpr int kCutsceneBytes = 7;

// Finds every locked access to a RIP-relative operand whose target lies inside
// [imageBase, imageBase + imageSize) and straddles a cache line:
//   - `xchg` with a memory operand (the lock is implicit in the opcode), and
//   - `lock`-prefixed instructions (F0).
// `data` is a copy of the memory that starts at `dataAddress`. At most `max`
// candidates are stored; `total` receives how many were found. Returns the
// number stored.
size_t Scan(const uint8_t* data, size_t size, uintptr_t dataAddress, uintptr_t imageBase,
    size_t imageSize, Candidate* out, size_t max, size_t& total);

// Addresses of every occurrence of `needle` in `data` (at most `max` stored).
size_t FindAll(const uint8_t* data, size_t size, const uint8_t* needle, size_t needleSize,
    uintptr_t dataAddress, uintptr_t* out, size_t max, size_t& total);

// A locked instruction decoded from memory, with its operand's address.
struct Lock {
    int length = 0;        // full instruction length
    int operandSize = 0;   // bytes accessed
    uintptr_t target = 0;  // effective address of the operand
    Kind kind = Kind::Locked;
};

// Decodes the instruction that starts at `code` (a copy; `size` bytes are
// readable) and lies at `rip`. Returns true only for a locked access to memory:
// `xchg` with a memory operand or a `lock`-prefixed instruction. `registers`
// holds RAX RCX RDX RBX RSP RBP RSI RDI R8..R15, in ModRM order, as they were
// when the thread was stopped; they give the operand's address.
bool DecodeLock(const uint8_t* code, size_t size, uintptr_t rip, const uint64_t* registers,
    Lock& out);

}  // namespace ht::splitlock
