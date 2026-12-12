#include "patches/splitlock_scan.h"

#include <string.h>

namespace ht::splitlock {

namespace {

bool InImage(uintptr_t address, uintptr_t imageBase, size_t imageSize)
{
    return address >= imageBase && address - imageBase < imageSize;
}

int32_t Disp32(const uint8_t* p)
{
    const uint32_t value = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    return static_cast<int32_t>(value);
}

bool IsLegacyPrefix(uint8_t byte)
{
    switch (byte) {
    case 0x66: case 0x67: case 0xf2: case 0xf3:  // operand, address, rep, repne
    case 0x2e: case 0x3e: case 0x26: case 0x36: case 0x64: case 0x65:  // segments
        return true;
    default:
        return false;
    }
}

// Whether an opcode (read after the prefixes and REX; `op2` only when op is
// 0x0f) can be an atomic access, and which of its /reg forms can. `forcedSize`
// is the operand size of the one instruction whose size does not follow from
// its prefixes.
bool AtomicOpcode(uint8_t op, uint8_t op2, int& regLow, int& regHigh, int& forcedSize,
    uint8_t rexW)
{
    if (op == 0x0f) {
        switch (op2) {
        case 0xb0: case 0xb1:  // cmpxchg
        case 0xc0: case 0xc1:  // xadd
        case 0xab: case 0xb3: case 0xbb:  // bts, btr, btc
            return true;
        case 0xba:  // group 8: bts, btr, btc with an immediate
            regLow = 5;
            return true;
        case 0xc7:  // cmpxchg8b / cmpxchg16b
            regHigh = 1;
            forcedSize = rexW ? 16 : 8;
            return true;
        default:
            return false;
        }
    }
    switch (op) {
    case 0x00: case 0x01: case 0x08: case 0x09: case 0x10: case 0x11:  // add, or, adc, sbb
    case 0x20: case 0x21: case 0x28: case 0x29: case 0x30: case 0x31:  // and, sub, xor
    case 0x38: case 0x39: case 0x86: case 0x87:  // cmp, xchg
        return true;
    case 0xfe: case 0xff:  // only /0 inc and /1 dec take a lock
        regHigh = 1;
        return true;
    default:
        return false;
    }
}

}  // namespace

const char* KindName(Kind kind)
{
    switch (kind) {
    case Kind::Xchg16: return "xchg r16,[mem]";
    case Kind::Xchg32: return "xchg r32,[mem]";
    case Kind::Xchg64: return "xchg r64,[mem]";
    case Kind::Locked: return "lock ... [mem]";
    }
    return "?";
}

size_t Scan(const uint8_t* data, size_t size, uintptr_t dataAddress, uintptr_t imageBase,
    size_t imageSize, Candidate* out, size_t max, size_t& total)
{
    total = 0;
    size_t stored = 0;
    const auto record = [&](const Candidate& candidate) {
        if (!InImage(candidate.target, imageBase, imageSize)
            || !Straddles(candidate.target, candidate.operandSize)) {
            return;
        }
        if (total < max) {
            out[stored++] = candidate;
        }
        ++total;
    };

    // Pass 1: xchg with a RIP-relative operand. 87 /r, mod = 00 and rm = 101;
    // the register in the reg field is free. 66 or REX.W in front makes it a
    // 16- or 64-bit access.
    for (const uint8_t* p = static_cast<const uint8_t*>(memchr(data, 0x87, size)); p;) {
        const size_t i = static_cast<size_t>(p - data);
        if (i + 6 > size) {
            break;
        }
        if ((p[1] & 0xc7) == 0x05) {
            Candidate candidate = {};
            candidate.site = dataAddress + i;
            candidate.length = 6;
            candidate.kind = Kind::Xchg32;
            candidate.operandSize = 4;
            if (i > 0 && p[-1] == 0x66) {
                candidate.site -= 1;
                candidate.length = 7;
                candidate.kind = Kind::Xchg16;
                candidate.operandSize = 2;
            } else if (i > 0 && (p[-1] & 0xf0) == 0x40) {
                // Only REX.W (0x08) widens it; 44 87 05 is still xchg r8d.
                candidate.site -= 1;
                candidate.length = 7;
                if (p[-1] & 0x08) {
                    candidate.kind = Kind::Xchg64;
                    candidate.operandSize = 8;
                }
            }
            candidate.target = dataAddress + i + 6 + static_cast<intptr_t>(Disp32(p + 2));
            record(candidate);
        }
        if (i + 1 >= size) {
            break;
        }
        p = static_cast<const uint8_t*>(memchr(p + 1, 0x87, size - i - 1));
    }

    // Pass 2: explicit lock prefix. F0 is itself an instruction start, so the
    // bytes after it can be read as prefix, REX, opcode, modrm.
    for (const uint8_t* p = static_cast<const uint8_t*>(memchr(data, 0xf0, size)); p;) {
        const size_t i = static_cast<size_t>(p - data);
        size_t j = i + 1;
        bool has66 = false;
        bool has67 = false;
        while (j < size && IsLegacyPrefix(data[j])) {
            has66 = has66 || data[j] == 0x66;
            has67 = has67 || data[j] == 0x67;
            ++j;
        }
        if (j >= size) {
            break;
        }
        uint8_t rex = 0;
        if ((data[j] & 0xf0) == 0x40) {
            rex = static_cast<uint8_t>(data[j++] & 0x0f);
        }
        if (j >= size) {
            break;
        }
        const uint8_t op = data[j++];
        uint8_t op2 = 0;
        if (op == 0x0f) {
            if (j >= size) {
                break;
            }
            op2 = data[j++];
        }
        int allowedRegLow = 0;
        int allowedRegHigh = 7;
        int forcedSize = 0;
        // With a 67 prefix rm = 101 is an absolute disp32, not RIP-relative.
        // REX.W (0x08) selects the 64-bit form; REX.R/X/B only extend registers.
        const bool atomic = AtomicOpcode(op, op2, allowedRegLow, allowedRegHigh, forcedSize,
                                (rex & 0x08) != 0)
            && !has67;
        const int operandSize = forcedSize ? forcedSize : has66 ? 2 : (rex & 0x08) ? 8 : 4;

        if (atomic) {
            if (j + 5 > size) {
                break;
            }
            const uint8_t modrm = data[j];
            const int reg = (modrm >> 3) & 7;
            if ((modrm & 0xc7) == 0x05 && reg >= allowedRegLow && reg <= allowedRegHigh) {
                Candidate candidate = {};
                candidate.site = dataAddress + i;
                candidate.length = static_cast<int>(j + 5 - i);
                candidate.target = dataAddress + j + 5 + static_cast<intptr_t>(Disp32(data + j + 1));
                candidate.operandSize = operandSize;
                candidate.kind = Kind::Locked;
                record(candidate);
            }
        }
        if (i + 1 >= size) {
            break;
        }
        p = static_cast<const uint8_t*>(memchr(p + 1, 0xf0, size - i - 1));
    }
    return stored;
}

bool DecodeLock(const uint8_t* code, size_t size, uintptr_t rip, const uint64_t* registers,
    Lock& out)
{
    size_t j = 0;
    bool lockPrefix = false;
    bool has66 = false;
    bool has67 = false;
    while (j < size) {
        const uint8_t byte = code[j];
        if (byte == 0xf0) {
            lockPrefix = true;
        } else if (byte == 0x66) {
            has66 = true;
        } else if (byte == 0x67) {
            has67 = true;
        } else if (byte != 0xf2 && byte != 0xf3 && byte != 0x64 && byte != 0x65
                   && byte != 0x2e && byte != 0x36 && byte != 0x3e && byte != 0x26) {
            break;
        }
        ++j;
    }
    if (j >= size) {
        return false;
    }
    uint8_t rex = 0;
    if ((code[j] & 0xf0) == 0x40) {
        rex = static_cast<uint8_t>(code[j++] & 0x0f);
    }
    if (j >= size) {
        return false;
    }
    const uint8_t op = code[j++];
    uint8_t op2 = 0;
    if (op == 0x0f) {
        if (j >= size) {
            return false;
        }
        op2 = code[j++];
    }
    int regLow = 0;
    int regHigh = 7;
    int forcedSize = 0;
    if (!AtomicOpcode(op, op2, regLow, regHigh, forcedSize, (rex & 0x08) != 0)) {
        return false;
    }
    // xchg with memory locks implicitly; everything else needs the F0 prefix.
    const bool exchange = op == 0x86 || op == 0x87;
    if (!lockPrefix && !exchange) {
        return false;
    }
    // With a 67 prefix the registers are 32-bit; not worth decoding.
    if (has67) {
        return false;
    }
    if (j >= size) {
        return false;
    }
    const uint8_t modrm = code[j++];
    const int mod = modrm >> 6;
    const int reg = (modrm >> 3) & 7;
    const int rm = modrm & 7;
    if (mod == 3 || reg < regLow || reg > regHigh) {
        return false;  // register operand, or a /reg form that is not atomic
    }

    uint64_t address = 0;
    bool disp32IsBase = false;  // SIB with base = 101 and mod = 00
    if (rm == 4) {              // SIB byte follows
        if (j >= size) {
            return false;
        }
        const uint8_t sib = code[j++];
        const int index = ((sib >> 3) & 7) + ((rex & 0x02) ? 8 : 0);
        const int base = (sib & 7) + ((rex & 0x01) ? 8 : 0);
        if (((sib >> 3) & 7) != 4) {  // 100 means no index
            address += registers[index] << (sib >> 6);
        }
        if ((sib & 7) == 5 && mod == 0) {
            disp32IsBase = true;
        } else {
            address += registers[base];
        }
    } else if (rm == 5 && mod == 0) {
        // RIP-relative: resolved below, once the displacement has been read.
    } else {
        address += registers[rm + ((rex & 0x01) ? 8 : 0)];
    }
    const bool ripRelative = rm == 5 && mod == 0;

    int64_t displacement = 0;
    if (mod == 1) {
        if (j >= size) {
            return false;
        }
        displacement = static_cast<int8_t>(code[j++]);
    } else if (mod == 2 || disp32IsBase || ripRelative) {
        if (j + 4 > size) {
            return false;
        }
        displacement = Disp32(code + j);
        j += 4;
    }
    const size_t afterOperand = j;
    if (op == 0x0f && op2 == 0xba) {  // bts, btr, btc with an immediate byte
        ++j;
    }

    out.length = static_cast<int>(j);
    out.operandSize = forcedSize ? forcedSize : has66 ? 2 : (rex & 0x08) ? 8 : 4;
    out.target = ripRelative
        ? static_cast<uintptr_t>(static_cast<intptr_t>(rip + afterOperand) + displacement)
        : static_cast<uintptr_t>(static_cast<intptr_t>(address) + displacement);
    out.kind = !exchange         ? Kind::Locked
               : has66           ? Kind::Xchg16
               : (rex & 0x08)    ? Kind::Xchg64
                                 : Kind::Xchg32;
    return true;
}

size_t FindAll(const uint8_t* data, size_t size, const uint8_t* needle, size_t needleSize,
    uintptr_t dataAddress, uintptr_t* out, size_t max, size_t& total)
{
    total = 0;
    size_t stored = 0;
    if (size < needleSize || needleSize == 0) {
        return 0;
    }
    const size_t last = size - needleSize;
    for (const uint8_t* p = static_cast<const uint8_t*>(memchr(data, needle[0], size)); p;) {
        const size_t i = static_cast<size_t>(p - data);
        if (i > last) {
            break;
        }
        if (memcmp(p, needle, needleSize) == 0) {
            if (total < max) {
                out[stored++] = dataAddress + i;
            }
            ++total;
        }
        p = static_cast<const uint8_t*>(memchr(p + 1, needle[0], size - i - 1));
    }
    return stored;
}

}  // namespace ht::splitlock
