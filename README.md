# Heattimizer

A `dxgi.dll` proxy for **Need for Speed Heat (Steam, x64)** that Heattimizer's
optimizations live in. It is built on Linux with MinGW-w64 and runs under Proton
(or plain Wine) as well as on Windows: one binary, no loader, no installer.

**Status: M2.** The proxy loads, forwards every `dxgi.dll` export to the real
system DLL, identifies the game build, honours the kill-switch, writes
`Heattimizer.log`, and applies one patch: `CutsceneDecode`.

M1 (the pass-through skeleton) was verified in the real game on 2026-12-10
under Proton - Experimental: loaded from the game folder 2.5 s after launch,
forwarded to the system `dxgi.dll`, whole startup 8 ms, 9 minutes of driving
and a kill-switch run without a single error.

## The patch: CutsceneDecode

Cutscenes stutter under Proton because the game's video decoder contains a
locked (atomic) 2-byte access that lies across a cache-line boundary, a
*split lock*. On Linux every such access raises an exception the kernel
handles, and throttles unless `kernel.split_lock_mitigate=0`. The kernel log
shows the game's worker threads taking these traps.

`CutsceneDecode` replaces that one instruction (`xchg ax, [rip+d]`) with a plain
store (`mov [rip+d], ax`). It removes the cause instead of hiding it behind the
sysctl. It is the same change as the MIT-licensed
[Need-for-Speed-Heat-CG-Fix](https://github.com/NorthLantern/Need-for-Speed-Heat-CG-Fix),
which was validated on exactly this exe build.

Result in the real game (2026-12-10, Proton - Experimental): the patch applied
one second after launch; the player reports smooth cutscenes at about 115 FPS
instead of 40-50 (frame generation off).

How it stays safe:

- **Only the validated build.** The exe's version and fingerprint must match.
- **Found by its bytes, never by a fixed address.** The 7 bytes are searched in
  the game's executable memory; a match anywhere but the known address is
  refused, and so is more than one match.
- **Read back.** The patch counts only when all 7 bytes read back as intended.
- **Logged and switchable.** `PATCH CutsceneDecode: APPLIED at ...` with
  original and new bytes. `[Patches] CutsceneDecode=0` turns it off.
- The game unpacks its code after the proxy loads, so the search repeats for up
  to 330 s. Each pass reads a copy of the executable memory (~0.2 s); memory is
  only read through `ReadProcessMemory`, so it cannot crash the game.

Caveat, inherited from CG-Fix: the plain store is not atomic across the two
cache lines. Its author marks concurrent readers of that value as not fully
ruled out.

The log also contains a **census** of every split lock in the game's code
(`splitlocks` lines): candidates for later patches, not touched now.

## How it is put together

| Piece | Where | What it does |
| --- | --- | --- |
| Export thunks | `src/proxy/dxgi_exports.h`, `dxgi_proxy.cpp` | Re-export the 22 names of the Windows 10/11 `dxgi.dll`; each is a 6-byte `jmp` through a pointer to the real function |
| Startup | `src/dllmain.cpp`, `core/app.cpp` | `DllMain` only binds the exports and starts a worker thread; everything else runs off the loader lock |
| Build detection | `core/build_info.cpp` | File version, PE headers, a cheap fingerprint and the Steam build id of `NeedForSpeedHeat.exe` |
| Config / kill-switch | `core/config.cpp` | `Heattimizer.ini` and `HEATTIMIZER_DISABLE=1` |
| Logging | `core/log.cpp` | `Heattimizer.log` beside the exe, unbuffered, previous run kept as `Heattimizer.prev.log` |
| Hooks | `core/hooking.cpp` | MinHook v1.3.4, linked and initialised but idle in M1 |

Three rules the code follows:

- **No log, no patches.** If `Heattimizer.log` cannot be written, the mod stays
  inert, because the log is the record of everything it does.
- **Never a null jump.** Every export slot starts out pointing at a stub that
  returns `E_NOTIMPL`, so a call can never crash even while DLLs are still
  loading. Exports the host's `dxgi.dll` lacks (17 of 22 under Proton
  Experimental's DXVK) keep that stub and are listed in the log.
- **Only the game is touched.** Anything else that picks up the proxy, such as
  `NeedForSpeedHeatTrial.exe` from the same folder, gets pure forwarding and a
  note in `Heattimizer.other.log`.

## Build

Needs `mingw-w64-gcc`, `cmake` (3.21+), `ninja` and `git` (MinHook is fetched
once and pinned to a commit). Optional, for the tests: `wine` and `python`.

```sh
cmake --preset mingw-release
cmake --build --preset mingw-release
```

Result: `build/mingw-release/dist/`

| File | Purpose |
| --- | --- |
| `dxgi.dll` | The mod. About 300 KB, imports nothing but Windows system DLLs |
| `Heattimizer.ini` | Default configuration |

`mingw-debug` is the same build with debug symbols. To build without network
access, point CMake at an existing MinHook checkout:
`-DHEATTIMIZER_MINHOOK_SOURCE_DIR=/path/to/minhook`.

## Install (Steam Play / Proton)

```sh
scripts/install-proton.sh                                  # finds the game by itself
scripts/install-proton.sh --game-dir "/path/to/Need for Speed Heat"
```

The script copies `dxgi.dll` and `Heattimizer.ini` into the folder that holds
`NeedForSpeedHeat.exe` and verifies the copy by hash.

**Where the DLL goes.** Into the game's install folder,
`steamapps/common/Need for Speed Heat/`, not into the Proton prefix under
`steamapps/compatdata/1222680/`. The prefix is Wine's C: drive; the game runs
from its real install folder, and the DLL search starts in the exe's own folder.

**Other mods.** Only one `dxgi.dll` can be active. If another mod's `dxgi.dll`
is already there (ReShade, the console unlocker, the DLSS mod) the installer
sets it aside as `dxgi.dll.bak` and says so; uninstalling puts it back. Frosty
mods are not affected.

## Test M1

The claim to verify: *the game runs identically to vanilla, and the log says the
proxy is active.*

1. **Install**, then launch the game from Steam and play for a few minutes.
2. **Read the log:**

   ```sh
   cat "$HOME/Gaming/Steam/steamapps/common/Need for Speed Heat/Heattimizer.log"
   ```

   It appears shortly after launch, when the game first loads its graphics
   stack (`dxgi.dll` is not a static import of the exe; measured: 2.5 s after
   the process starts). Lines that matter:

   | Line | Must say |
   | --- | --- |
   | `host` | `Wine 11.0 (...)` (the Proton version's Wine) |
   | `proxy` | `22 exports, 5 bound to the system DLL, 17 stubbed` (with Proton Experimental; the split varies by Proton version) |
   | `build.version` | `1.0.60.7040` |
   | `build.steam` | `appid=1222680 buildid=10351341` |
   | `build.verdict` | `KNOWN - Need for Speed Heat 1.0.60.7040, Steam build 10351341` |
   | `minhook` | `v1.3.4 initialised (idle) - no hooks created` |
   | `PATCH CutsceneDecode` | `APPLIED at 0x... (rva 0x0e6d749b): 66 87 05 5D 99 29 02 -> 66 89 05 5D 99 29 02` |
   | last line | `FINAL STATE: ACTIVE - 1 patch applied (CutsceneDecode)` |

3. **Confirm which `dxgi.dll` was loaded.** In Steam, set the game's launch
   options to `PROTON_LOG=1 %command%`, launch once, then:

   ```sh
   grep -i 'dxgi\.dll' ~/steam-1222680.log | grep Loaded
   ```

   Two lines: the game folder's `dxgi.dll` first, then
   `C:\windows\system32\dxgi.dll` behind it.
4. **Kill-switch.** Set the launch options to `HEATTIMIZER_DISABLE=1 %command%`
   and launch. The log must end with
   `FINAL STATE: DISABLED (kill-switch HEATTIMIZER_DISABLE=1) - proxy loaded and
   forwarding, nothing else touched`, and there must be no `minhook` line.
   Remove the launch option afterwards.
5. **Vanilla comparison.** `scripts/uninstall-proton.sh`, play the same route,
   compare. With M1 there is nothing to measure yet: input, framerate, visuals
   and loading must simply be the same.

If the game fails to start, delete `dxgi.dll` from the game folder. That
restores vanilla unconditionally.

## Uninstall

```sh
scripts/uninstall-proton.sh           # removes dxgi.dll, restores a saved dxgi.dll.bak
scripts/uninstall-proton.sh --purge   # also removes Heattimizer.ini and the logs
```

## Configuration

`Heattimizer.ini` beside the exe. Changes apply on the next launch.

| Key | Default | Meaning |
| --- | --- | --- |
| `[General] Enabled` | `1` | `0` = load the proxy and do nothing else (same as the kill-switch) |
| `[General] LogLevel` | `info` | `trace`, `debug`, `info`, `warn`, `error`, `off` |
| `[General] BuildHash` | `fingerprint` | `fingerprint` (default, under 1 ms), `full` (SHA-256 of the whole 336 MB exe, about 1.3 s at launch), `off` |
| `[Patches] CutsceneDecode` | `1` | Replaces the split lock of the video decoder with a plain store (see "The patch") |
| `[Patches] CpuThreads` | `1` | M3 |
| `[Patches] DevConsole`, `Dlss` | `0` | M4 |
| `[Diagnostics] ProfileSeconds` | `0` | Sampling profiler: seconds to run after launch, a report in the log every 30 s. 0 = off |
| `[Diagnostics] ProfileMode` | `cpu` | `cpu`: samples follow CPU time (where the CPU goes). `uniform`: every thread in turn (where threads wait) |

The patch switches are read and echoed but have no effect until the milestone
that ships them.

The build fingerprint is `SHA-256(size ‖ first 64 KiB ‖ last 64 KiB)` of
`NeedForSpeedHeat.exe`. It costs nothing measurable, unlike a hash of the whole
file, and still tells builds apart. The validated build's whole-file SHA-256, for
`sha256sum`, is `573f91d6984b5dcfbbeacc7ef92ca2d89b46a76b328d71411747b17cd187106c`.

## Testing the mod itself

```sh
python3 tests/check_binary.py build/mingw-release/dist/dxgi.dll   # static, host only
tests/run_wine_tests.sh                                           # runtime, under Wine
ctest --test-dir build/mingw-release                              # both
```

`run_wine_tests.sh` uses a private, display-less Wine prefix
(`~/.cache/heattimizer/wineprefix`); it never launches the game and never
touches the game's Proton prefix or `~/.wine`. With
`--inspect "<path to NeedForSpeedHeat.exe>"` it also runs build detection on the
real exe, read-only.

### The profiler

With `[Diagnostics] ProfileSeconds=N`, the proxy samples for N seconds: about
once per millisecond it suspends one other thread, records its instruction
pointer and resumes it. With `ProfileMode=cpu` (the default) the thread is
picked in proportion to the CPU time it used in the last second, so idle
threads are never sampled and the samples show where the CPU goes;
`ProfileMode=uniform` takes every thread in turn.

Every 30 seconds `Heattimizer.log` gets a report:
- CPU time per thread group (`Job*`, `MainLoop`, ...) and the busiest threads;
- how much time is spent in game code, system calls and elsewhere;
- the split-lock instructions threads keep getting stopped at;
- the hottest other game code, each address with the 16 bytes before and
  after it (enough to disassemble), and the hottest 256-byte regions, so a
  loop shows as one line.

It patches nothing, costs about 1-3% of one core while it runs, and stops by
itself.

### Measuring a session from outside (Linux)

`scripts/measure_session.py` watches a running game from `/proc` and `/sys`,
read-only, without touching the game or its folder: CPU time per thread group
and on P- versus E-cores, CPU clocks, package temperature, and GPU load,
clock, power and temperature from `nvidia-smi`. Results are saved under
`results/` for A/B comparison:

    scripts/measure_session.py --wait --warmup 90 --seconds 180 --label baseline
    scripts/measure_session.py --compare results/<a>.json results/<b>.json

## Troubleshooting

| Symptom | Cause and fix |
| --- | --- |
| No `Heattimizer.log` | The proxy was not loaded. Is `dxgi.dll` beside `NeedForSpeedHeat.exe`? Is another Proton tool or launch option in play? Check with step 3 |
| Log ends in `FATAL: cannot forward to the system dxgi.dll` | The real `dxgi.dll` could not be loaded; the proxy refused to load. Remove `dxgi.dll` and report the log |
| `build.verdict: UNKNOWN` | A different build of the exe. Harmless in M1 (nothing is patched); from M2 on the signature scan decides |
| `FINAL STATE: FAILED` | MinHook could not initialise; the mod runs vanilla |
| `patch.cutscene: UNSUPPORTED` | Nothing was patched. The log says why: not the validated build, the 7 bytes were not found in 330 s, or they were found more than once |
| `FINAL STATE: ... 0 patches applied` | `CutsceneDecode` is off in the ini, or was refused (see the line above) |
| Game starts but graphics look wrong | Not expected from a pass-through proxy. Remove `dxgi.dll`; if the problem goes away, send `Heattimizer.log` |

## Benchmarking notes

For M2 and M3 the protocol is: same route, same settings, 3+ runs, average FPS,
1% lows and CPU load (MangoHud: `mangohud %command%`). Two things to keep
constant, or A/B deliberately, because both change Proton performance on their
own:

- `kernel.split_lock_mitigate=0` (`sudo sysctl kernel.split_lock_mitigate=0`)
  roughly doubles Proton performance on Alder Lake and newer. Measure with it
  `0` and `1`.
- Proton version (stock versus GE) and the sync options (ESync, FSync, ntsync).

Heattimizer itself has no runtime cost in M1: after the worker thread finishes,
the only overhead is one jump per `dxgi.dll` call.

## What comes next

- **Split-lock mitigation:** not pursued. Normal play is run with
  `kernel.split_lock_mitigate=0`; the job-code sites that would need patching
  are documented in `STATE.md`.
- **M3 (in progress):** measure where the CPU goes (the tools above), then
  A/B Frostbite's thread settings (`user.cfg`), thread placement on the
  P- and E-cores, and any idle-spinning code the CPU profile turns up.
- **M4 (stretch):** Frostbite dev console, TAA to DLSS.

Licences of linked libraries: `THIRD_PARTY_NOTICES.md`.
