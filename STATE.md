# Heattimizer - state and plan

Handoff notes. Last updated 2026-12-11, session 2. **Read this first when
resuming.** Build, install and test commands are in `README.md`.

## Where things stand

- **M1 code is complete** in this folder. Builds with zero warnings for
  `mingw-release` and `mingw-debug`; artifacts in `build/mingw-release/dist/`.
- **Automated verification passes:** 48/48 runtime checks under local Wine 11.23
  (`tests/run_wine_tests.sh --inspect "<path to NeedForSpeedHeat.exe>"`), 9
  static checks (`tests/check_binary.py`), and `ctest`.
- **M1 real-game run #1 (2026-12-10 21:54, Proton - Experimental): the load,
  forward and log criteria pass.** About 9 minutes of driving with
  `PROTON_LOG=1`:
  - Proton's log shows exactly one load of
    `S:\steamapps\common\Need for Speed Heat\dxgi.dll`, 2.5 s after the game
    process started, never unloaded, followed by `d3d11.dll` and the system
    `dxgi.dll` behind it.
  - `Heattimizer.log`: `build.verdict    : KNOWN`, MinHook idle, last line
    `FINAL STATE: ACTIVE - pass-through only, 0 patches applied`. The whole
    startup took 8 ms of wall time (21:54:06.817 to .825).
  - No unhandled exception, no `err:` line in the game process, no exception
    with its instruction pointer inside the proxy. The 205 exceptions in the
    log are benign software ones (thread naming, longjmp).
- **M1 is verified** (2026-12-10): the kill-switch run passes every check
  (`DISABLED (kill-switch ...)`, hashing skipped, no MinHook, no patch activity).
- **M2 works in the real game (2026-12-10 22:31, user-confirmed).** The
  patch applied at the very first search, 1 s after the proxy loaded (the code
  was already unpacked; 297 MB scanned, signature found exactly once at
  0x14e6d749b). User report with frame generation off: cutscenes are smooth at
  about 115 FPS instead of 40-50.
- **Second profile done (2026-12-10 23:22)** with three reports taken under
  `split_lock_mitigate=1`: seven global atomic stores in the job code cause
  99% of the split-lock stalls under mitigation. Details and options under
  "Resume here". No further patch has been made.
- **Snapshot of the working build: `snapshots/0.2.0-m2/`** (dxgi.dll identical
  to the installed one, normal ini, source tarball, both profile logs, the
  kernel's split-lock reports, checksums, NOTES.md).
- The mod is currently **installed** in the game folder as **0.2.0 (M2)**
  (`dxgi.dll`, `Heattimizer.ini` with `CutsceneDecode=1` and
  `ProfileSeconds=0`, i.e. the profiler off). Apart from that
  install, the game folder, the game's Proton prefix and both Proton installs
  were never modified by the agent (checked by before/after listings).
- Since 2026-12-11 the folder is a git repository, pushed to
  https://github.com/CyrixJD115/Heattimizer (public, GPL-3.0, branch `main`).
- **Session 2 (2026-12-11):** split-lock mitigation dropped by the user; M3
  (CPU/FPS) started. New CPU-weighted profiler and an external session
  sampler are built and tested, not installed. See "Resume here" below.

## Resume here (session 2): M3, CPU and FPS

**The user dropped the split-lock mitigation work (2026-12-11):** they keep
`kernel.split_lock_mitigate=0`. Do not patch the seven job-code sites below
or build sysctl scripts unless they ask. The section below stays as a record.

Built and tested, **not installed** (0.2.1, milestone `M3-dev`):
- Profiler `ProfileMode=cpu` (new default): samples follow each thread's CPU
  time of the last second (stride scheduling over `GetThreadTimes`), so idle
  threads get no samples. The 30-s report now has CPU per thread group and
  per thread, the top 20 hot addresses with 16 bytes before and after each,
  and the top 12 hot 256-byte regions. `ProfileMode=uniform` is the old
  behaviour. Selftest proves it: a spinner thread beside an idle one is
  measured at 0.96 cores and gets 100% of the samples.
- `scripts/measure_session.py`: external, read-only sampler (per-thread CPU
  from /proc, P/E placement, clocks, coretemp, nvidia-smi), JSON in
  `results/` (git-ignored), `--compare` for A/B, `--wait --warmup` to start
  it before the game.
- Unit tests 66/66, Wine suite 45/45, 0 warnings. The log version check in
  `run_wine_tests.sh` now reads the version from the sources.

Facts for M3:
- The game folder has **no `user.cfg`**: Heat runs on Frostbite's default
  thread settings.
- The DLL loads 2.5 s after launch, after the job pool exists, so it cannot
  change the job thread count of the running game. Only `user.cfg` (read at
  boot) can. The DLL's runtime levers: thread placement and priority, and
  patching hot code (such as idle spinning).
- CPU: i5-12450H, CPUs 0-7 = 4 P-cores with HT (4.4 GHz), 8-11 = 4 E-cores
  (3.3 GHz). RAPL energy is root-only; coretemp and nvidia-smi are readable.
  `perf` is not installed.
- The known "CPU load fix" (Octanium91/NFS_Heat_CPU_Load_FIX, checked
  2026-12-11) writes exactly: `Thread.ProcessorCount <cores>`,
  `Thread.MaxProcessorCount <cores>`, `Thread.MinFreeProcessorCount 0`,
  `Thread.JobThreadPriority 0`, `GstRender.Thread.MaxProcessorCount
  <logical CPUs>` (here 8, 8, 0, 0, 12). It publishes no measurements.
  Whether Heat honours it shows in the number of `Job*` threads.

Plan (each step needs the user: install, ini edit, game launch):
1. Baseline: install 0.2.1 with `ProfileSeconds=300`, user drives free roam;
   `measure_session.py --wait --warmup 90 --seconds 180 --label baseline` runs
   alongside.
2. Same route with a `user.cfg` variant; compare. Variants: the CPU-load-fix
   values above, then fewer job threads if the profile shows idle spinning.
3. From the CPU profile: disassemble the hot regions (bytes are in the log;
   `x86_64-w64-mingw32-objdump -D -b binary -mi386:x86-64`) and look for spin
   loops, then decide on DLL-side fixes (placement, spin patches).

## The seven hot split locks (dropped by the user, kept as a record)

### What the second profile showed (2026-12-10 23:16-23:22, 6 min)

Reports 5-7 were taken with `kernel.split_lock_mitigate=1`, reports 1-4 with 0:

| condition | share of all samples at split locks |
| --- | --- |
| mitigate=0 | 0.0-0.9% |
| mitigate=1 | 2.9-5.0% |

The sampler is uniform over ~71 threads, so 5% means about 3.5 threads fully
stalled on split locks. Seven instructions account for 99% of it. All are the
compiler's idiom for a sequential-consistent store to a misaligned *global*,
`xchg reg,[rip+disp32]`, run by many job threads.

| samples (mitigate=1) | site (rva) | bytes | global (rva) | threads |
| --- | --- | --- | --- | --- |
| 1159 | 0x00a930868 | `4C 87 05 50 DB E7 05` xchg **r8** (64-bit) | 0x0107ae3bf | Job7/8/9 |
| 765 | 0x00c63ca74 | `87 05 05 EB 80 FF` xchg eax | 0x00be4b57f | Job2 |
| 291 | 0x00951dd9d | `87 0D 9C 60 BE FD` xchg ecx | 0x007103e3f | Job1/4/7 |
| 227 | 0x0085e71a7 | `48 87 0D D0 1A 55 03` xchg rcx | 0x00bb38c7e | Job0/1/9 |
| 185 | 0x006cfc041 | `87 15 78 D7 90 0C` xchg edx | 0x0136097bf | Job0/1/10 |
| 157 | 0x007ac5ed3 | `48 87 0D 23 B0 F3 06` xchg rcx | 0x00ea00efd | Job0/1 |
| 92 | 0x00b07bd4a | `48 87 05 EC 27 43 FC` xchg rax | 0x0074ae53d | Job0 |

The 16 bytes before each site are in
`snapshots/0.2.0-m2/evidence/Heattimizer.profile2-mitigate1.log`.
**Corrected in session 2** (the session-1 reading was wrong; the profiler
also printed every site as `r32, 4 bytes` because of a REX.W decoding bug,
fixed in session 2, see below). Decoded before-bytes:

| site | stored value | target's line offset | bytes in line A / B |
| --- | --- | --- | --- |
| 1 | `mov r8d,[rip+..]` (zero-extended 32-bit copy of another global), stored as **64-bit** | 63 | 1 / 7 |
| 2 | `mov al,[rip+..]` after a virtual call: only al meaningful, upper eax bytes are leftover junk | 63 | 1 / 3 |
| 3 | `mov cl,1` / `xor cl,cl`: only cl meaningful, upper ecx bytes junk | 63 | 1 / 3 |
| 4 | rcx straight after a `call` (64-bit, value unknown) | 62 | 2 / 6 |
| 5 | edx straight after a `call` (32-bit, value unknown) | 63 | 1 / 3 |
| 6 | rcx straight after a `call` (64-bit, value unknown) | 61 | 3 / 5 |
| 7 | `mov rax,[rip+..]` (64-bit copy of another global) | 61 | 3 / 5 |

Sites 2 and 3: the compiler stores 4 bytes but only the low byte carries the
value, and that byte sits alone in line A, so a plain `mov` writes it whole.
Sites 4-6 store a call-clobbered register right after a call; why the
compiler expects a value there is not understood (an interprocedural
convention, or a protector stub standing in for an instruction).

Loading (first 30 s, either condition) adds ~129 heap-based sites: atomic
stores into misaligned fields of objects (`xchg ebx,[rdi+0x80]` and the like).
Not fixable from code, and gone once playing.

### What a fix would cost

`xchg reg,[rip+d]` -> `mov [rip+d],reg` is the same one-byte change (87 -> 89)
as the cutscene patch, and is valid whenever the old value exchanged into the
register is unused, which holds for a plain `atomic = value`. But the
replacement is not atomic across the cache line:

- Byte-valued stores (sites 2, 3): the meaningful byte cannot tear. Low
  risk. Together **37%** of the stall samples.
- Everything else (sites 1, 4, 5, 6, 7; **63%**, site 1 alone 40%): a
  concurrent reader can see one line's bytes new and the other's old. Five of
  them are 64-bit; at least sites 1 and 7 copy whole values between globals.
- All of them lose the full memory barrier of the lock (plain stores on x86
  keep release order; sequential-consistent round trips would not survive).

Why "most" is not enough: under mitigate=1 the kernel handles each trap
with a ~10 ms sleep behind one system-wide semaphore, so stall time scales
with the trap count. Removing 37% of traps leaves ~3% of all samples stalled,
i.e. still about two threads blocked. Making mitigate=1 playable very likely
needs site 1 at least, probably all seven.

The on-disk exe cannot supply the after-bytes: every site lies in the packed
`.sbss` section (va 0x053d7000, 0xe0000020) and reads as noise in the file
(checked read-only in session 2). They can only be captured at runtime from
inside the proxy, which means one more game run.

### Options (not decided; nothing is patched)

1. Patch only the byte-valued sites (2 and 3) with `mov`,
   behind a new `[Patches]` switch, then measure whether mitigate=1 is
   playable.
2. An "unlocked exchange" that keeps the register semantics exactly: a code
   cave with `push r10 ; mov r10,[target] ; mov [target],reg ; mov reg,r10 ;
   pop r10 ; jmp back`, reached by a 7-byte `jmp rel32` + 2 NOP at the site.
   It removes the "is the old value used?" question, but not the lost
   atomicity, and it is hand-assembled code in the game.
3. Keep the sysctl and make it persistent, a one-time
   `echo 'kernel.split_lock_mitigate = 0' | sudo tee /etc/sysctl.d/99-split-lock.conf`.
   Zero risk, and no more retyping it.

Before patching any site, log the 16 bytes AFTER it too (the profiler logs
before + lock only): a read of the register further down without a
redefinition means the old value is used and a plain `mov` is wrong there.

### Open

- Where the mitigation time is spent (kernel handler or Wine's SIGBUS
  handler) was not determined. Wine registers its SIGBUS handler in
  `dlls/ntdll/unix/signal_x86_64.c`; the split-lock specific code was not
  found by name in the master copy. GitHub code search needs authentication.
- Source history is in git from 2026-12-11 on; the 0.2.0 source is also the
  tarball in `snapshots/0.2.0-m2/`.
- M3 (job-thread CPU load) is untouched: with the sysctl at 0 the game burns
  5.4 cores of user time in Job0-11.

## Session 2 (2026-12-11)

- Fixed a decoder bug in `src/patches/splitlock_scan.cpp`: REX.W was tested
  as `rex & 1` (that is REX.B). The profiler's `DecodeLock` and census pass 2
  reported 64-bit accesses as 32-bit; census pass 1 treated any REX as
  64-bit (`44 87 05` is still `xchg r8d`). New unit checks cover 48, 4C, 44
  and 41 prefixes; unit tests 60/60, Wine suite 45/45, 0 warnings. Affects
  logging only, not CutsceneDecode. The rebuilt DLL is **not** installed.
- Re-decoded the seven hot sites (table above): the low-risk share is 37%,
  not 83%.

## Decisions made in session 1 (confirm or overrule)

1. **Export list: 22 names** - the union of the real `dxgi.dll` export tables of
   Windows 10 19041 and Windows 11 26100, plus two early-Windows-10 names. The
   34 legacy `D3DKMT*` / `OpenAdapter10*` names are deliberately left out
   (Windows 10+ does not have them). Source and rationale: `src/proxy/dxgi_exports.h`.
2. **"Build hash" defaults to a fingerprint** (SHA-256 over size + first and
   last 64 KiB, under 1 ms). `BuildHash=full` is opt-in because hashing the
   whole 336 MB exe costs about 1.3-1.9 s of one core.
3. **The build verdict is informational in M1** (nothing is gated on it).
   Gating and the signature scan arrive with M2.
4. **No log, no patches:** if `Heattimizer.log` cannot be written the mod stays inert.
5. **MinHook v1.3.4 is linked and initialised but idle**; no hook is created.
6. **Tests live in the repo** (`tests/`) and run under a private, display-less
   Wine prefix (`~/.cache/heattimizer/wineprefix`).
7. **MinHook is built from its pinned sources by our own CMake target**; its
   upstream CMakeLists is not used.

## Facts about the target (measured; do not re-derive)

- Steam appid **1222680** (not 1221358), buildid 10351341, file version
  1.0.60.7040. Exe: 336,545,280 bytes, PE timestamp 0x614c9192,
  SHA-256 `573f91d6984b5dcfbbeacc7ef92ca2d89b46a76b328d71411747b17cd187106c`,
  fingerprint `8d8333922450d6cc494a8613c4ff8875f40df0817acb06a9ab8c250f50fbff87`.
- The exe's only static import is `Core/Activation64.dll`, so `dxgi.dll` is
  loaded later, through `d3d11.dll`'s import table, when the renderer starts.
  The log therefore appears some seconds after launch.
- `NeedForSpeedHeatTrial.exe` (420 MB) sits in the same folder; the proxy
  passes through for anything that is not exactly `NeedForSpeedHeat.exe`.
- Install folder: `~/Gaming/Steam/steamapps/common/Need for Speed Heat`.
  Prefix: `~/Gaming/Steam/steamapps/compatdata/1222680`, created by
  Proton - Experimental `experimental-11.0-20261203b` (Wine 11.0, DXVK 3.1.1).
- Proton sets `dxgi=n`, `d3d11=n` and similar overrides. An app-folder proxy
  still loads first: verified in Proton Experimental's own loader (proxy, then
  `d3d11.dll`, then the system `dxgi.dll`).
- DXVK's `dxgi.dll` exports only 5 of the 22 names; the other 17 stay on the
  `E_NOTIMPL` stub under Proton.
- Machine: i5-12450H, RTX 3050 Laptop, `kernel.split_lock_mitigate=0`,
  ntsync in use, MangoHud installed.
- The user runs lsfg-vk frame generation through their own "steamizmer" tool,
  which caps the game at 48 FPS. Keep that in mind for every benchmark: average
  FPS is capped, so CPU load and frame time are the numbers that matter.
- Stated goal: gains that do not depend on setting
  `kernel.split_lock_mitigate=0`. That sysctl is kernel-wide and a DLL cannot
  change it; the mod's lever is doing less work per frame (M2, M3).

## Known gaps and caveats

- The real game has not been tested; real Windows has not been tested.
- A headless harness using Proton Experimental's Wine + DXVK gave loader-level
  evidence only: DXGI calls hang in DXVK's initialisation without a display,
  identically **without** the proxy. The cause was not found (it is not the
  Vulkan layers and not the Wayland driver). Do not chase this again without a display.
- Verified in the real launch of 2026-12-10: `self` is reported as
  `S:\steamapps\common\Need for Speed Heat\dxgi.dll`, and `compat_tool=` lists
  Proton - Experimental and SteamLinuxRuntime_4.
- Not tested on real Windows.

## M2

### Findings of 2026-12-10 (the investigation behind M2)

**The cutscene stutter is caused by "split locks" in the game's code.** A split
lock is a locked (atomic) memory access that straddles a cache-line boundary.
On Linux every one of them raises an exception the kernel handles, and with
`kernel.split_lock_mitigate=1` (the default) throttles. That is why the game
behaves better with `split_lock_mitigate=0`: the sysctl hides the symptom.

Evidence:
- Kernel log, during the game run of 21:54 (image base 0x140000000):
  `x86/split lock detection: #AC: Job1..Job11 took a split_lock trap at address:
  0x146cfc041` (9 threads), `0x14b201a02`, `0x14c63ca74`. These are instruction
  addresses: RVAs 0x06cfc041, 0x0b201a02, 0x0c63ca74. The kernel logs only the
  first one per thread, so there are more. Even with mitigate=0 each one still
  costs a trap.
- `NorthLantern/Need-for-Speed-Heat-CG-Fix` (MIT licence, checked): a
  `dinput8.dll` that changes one byte at RVA `0x0e6d749b`:
  `66 87 05 5D 99 29 02` (`xchg ax, [rip+0x229995d]`, an implicit lock) becomes
  `66 89 05 5D 99 29 02` (`mov [rip+0x229995d], ax`). The target is the word at
  RVA `0x10970dff`, whose two bytes sit in different cache lines
  (0xdff mod 64 = 63), so the `xchg` is a true split lock. Its author confirms
  this removes the cutscene stutter. Caveat from its source: the plain store
  is not atomic across the two cache lines ("concurrent-observer compatibility
  is not fully established").
- CG-Fix allow-lists exe SHA-256 `573f91d6...06c`, which is exactly this
  machine's exe: the fix was validated on this build.
- Game data is 34 GB of Frostbite `.sb`/`.toc` bundles; no loose video files.

Difference to CG-Fix: it uses a hard-coded RVA and a full-file SHA-256. Ours
must find the site by signature at runtime.

### Status of M2 (2026-12-10, built and installed)

- `src/patches/splitlock_scan.*`: pure scanner. Finds `xchg` with a memory
  operand and `lock`-prefixed instructions whose RIP-relative target lies inside
  the image and across a cache-line boundary. Unit-tested on synthetic code.
- `src/patches/cutscene_decode.*`: walks the main module's executable memory
  with `VirtualQuery` and reads it only through `ReadProcessMemory` (a page the
  game is re-protecting makes the read fail instead of crashing). Searches for
  the 7 validated bytes at growing intervals (0 s to 330 s). Patches only when
  the build is KNOWN, the signature is found exactly once and at rva
  0x0e6d749b, the page protection is restored and the 7 bytes read back.
  Refuses in every other case and says why.
- No dry run: the patch applies on the first run when every check passes (the
  user asked for M2 directly). The census is logged before the patch.
- Tests: `ht_selftest.exe unit` has 44 checks; `tests/run_wine_tests.sh` 45.

### Notes

- Detours go through `core/hooking.cpp`; MinHook is already linked.
- The game process cannot be read from the agent shell (`ptrace_scope=1`), so
  memory inspection has to happen from inside the proxy.

## Lessons from session 1 (so they are not repeated)

- `printf("%ls")` converts through the ANSI code page, not UTF-8. Use
  `util::Utf8<>` for anything that reaches the log.
- Never `cp` onto a path that may be a symlink inside a Steam or Proton folder:
  the write goes through to the original. `rm -f` the link first.
- Do not run the `proton` script standalone for tests; it writes into the
  Proton installation.
- The install and uninstall scripts refuse to run while the game is running.
  That is intended.
- A suspended thread reports its *next* instruction: time spent inside an
  instruction shows up right after it. A sampler must look for "stopped after
  a locked instruction", not only "stopped on one" (99.7% of samples of a real
  split lock were "after" under Wine with mitigate=0).
- The profiler samples threads uniformly, so with ~71 mostly idle threads
  "in game code" is only 5-9% of samples. Ranking within game code is still
  right; shares of all samples are diluted by a factor of ~threads/busy-threads.
- `87` -> `89` turns `xchg reg,[mem]` into `mov [mem],reg` for every operand
  size; only valid when the exchanged-in old value is unused.
