// Heattimizer.ini reader.
#pragma once
#include "core/log.h"

namespace ht::config {

enum class HashMode { Fingerprint, Full, Off };

struct Config {
    bool enabled = true;
    log::Level logLevel = log::Level::Info;
    HashMode hashMode = HashMode::Fingerprint;

    // Diagnostics. [Diagnostics] ProfileSeconds: how long to sample the game's
    // threads after launch. 0 = off. ProfileMode: cpu (samples follow CPU
    // time) or uniform (every thread in turn).
    int profileSeconds = 0;
    bool profileUniform = false;

    // Patch switches. Read and echoed from M1 on; nothing consumes them
    // before the milestone that implements the patch.
    bool cutsceneDecode = true;  // M2: cutscene / video decode path
    bool cpuThreads = true;      // M3: runtime CPU thread caps / affinity
    bool devConsole = false;     // M4: Frostbite dev console
    bool dlss = false;           // M4: TAA -> DLSS
};

// Reads `path`. Returns false (leaving `cfg` untouched) when there is no such
// file. Unknown keys are ignored; unparseable values keep their default.
bool Load(const wchar_t* path, Config& cfg);

const char* ToString(HashMode mode);

}  // namespace ht::config
