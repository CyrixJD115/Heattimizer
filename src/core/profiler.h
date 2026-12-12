// Diagnostic sampling profiler. It shows which threads use the CPU, where in
// the game's code they spend it, and at which split locks they keep getting
// stopped. It patches nothing.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ht::profile {

// Which thread gets the next sample.
enum class Mode {
    // In proportion to the CPU time each thread used in the last second, so
    // the samples show where the CPU goes. Idle threads are never sampled.
    Cpu,
    // Every thread in turn, idle or not: shows where threads wait, and which
    // split locks they keep stopping at (the M2 investigation).
    Uniform,
};

// For `durationSeconds`, about once per millisecond: suspend one other thread
// of the process, record its instruction pointer, resume it. A report goes to
// the log every 30 seconds and at the end; it includes the CPU time of every
// thread. `imageBase`/`imageSize` describe the code of interest (the game's).
// Returns false when it could not start.
bool Run(uintptr_t imageBase, size_t imageSize, int durationSeconds, Mode mode,
    bool (*stopping)());

const char* ToString(Mode mode);

}  // namespace ht::profile
