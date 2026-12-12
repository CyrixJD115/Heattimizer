// M2: the split lock of the cutscene / video decode path.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ht::patches {

// Base and size of the main executable's image in memory.
bool MainImage(uintptr_t& base, size_t& size);

// Finds the validated instruction by its bytes (splitlock::kCutsceneOriginal)
// and replaces the atomic exchange with a plain store.
//
// The game's code may still be packed when this is called, so the image is
// searched again at growing intervals until `deadlineMs` has passed. `stopping`
// (may be null) is polled while waiting. `expectedRva` only vetoes: a match at
// any other address is refused. 0 disables the veto.
//
// Returns true only when the patch was applied and read back. Every outcome is
// logged; nothing else in the image is modified.
bool RunCutsceneDecode(uintptr_t imageBase, size_t imageSize, uint32_t deadlineMs,
    uintptr_t expectedRva, bool (*stopping)());

}  // namespace ht::patches
