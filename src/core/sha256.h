// SHA-256 (FIPS 180-4). Dependency-free so it can be unit-tested anywhere.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ht::sha256 {

constexpr size_t kDigestSize = 32;
constexpr size_t kHexSize = kDigestSize * 2 + 1;

struct Context {
    uint32_t state[8];
    uint8_t block[64];
    size_t blockLength;
    uint64_t length;  // total bytes fed so far
};

void Init(Context& context);
void Update(Context& context, const void* data, size_t size);
// Writes 32 raw bytes and invalidates the context.
void Final(Context& context, uint8_t out[kDigestSize]);
// Lowercase hexadecimal form, 65 bytes including the terminator.
void ToHex(const uint8_t digest[kDigestSize], char out[kHexSize]);

}  // namespace ht::sha256
