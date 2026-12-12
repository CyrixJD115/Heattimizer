# NFS Heat Optimization Mod — Research Brief & Plan
**Project codename candidates:** see §7 · **Owner:** CyrixJD115 · **Prepared by:** Furyx, 2026-12-10
**Game:** Need for Speed Heat — Steam PC (Windows + Linux/Proton) · **Engine:** Frostbite 3, DX11

---

## 1. Mission

Build a **single lightweight DLL mod** for NFS Heat that:
1. **Optimizes video decode** (the pre-rendered cutscene path — known stutter source)
2. **Is not CPU-intensive** — the mod itself must cost ~0 CPU; Heat already has a
   notorious 90–100% CPU load problem, we don't add to it
3. **Minor performance optimizations** (beyond decode) — safe, measured, reversible
4. **Works on Windows AND Linux/Proton** — same binary should load in both

Deliverable style: one `dxgi.dll` (or `dinput8.dll`) proxy beside `NeedForSpeedHeat.exe`,
runtime sig-scanning, APPLIED/UNSUPPORTED logging, graceful exit on unknown builds.

---

## 2. Primary target: the video/cutscene decode path

**Reference implementation (STUDY FIRST):**
- `NorthLantern/Need-for-Speed-Heat-CG-Fix` — https://github.com/NorthLantern/Need-for-Speed-Heat-CG-Fix
  - Ships a `dinput8.dll` that finds "an expensive operation in a decoding path"
    at runtime and patches it — directly attacks pre-rendered cutscene stutter
  - Runtime signature validation against the expected exe build; writes
    `HeatCGFix.log` with APPLIED / ACTIVE / UNSUPPORTED states
  - Verified on the **Steam x64 build**; pure memory patch, exe untouched on disk
  - Full C++ source included → **our skeleton**

**RE task list for the decode path:**
- [ ] Run Heat with CG-Fix enabled, dump its log + patched addresses/ranges
- [ ] Diff the patched region in Ghidra/x64dbg: identify the decode call
      (Bink/TeX video decoder? Frostbite's own `VideoDecode`?) and what the
      patch actually changes (skip loop? thread offload? buffer size?)
- [ ] Decide: re-implement CG-Fix's patch ourselves (license permitting) or
      go beyond — e.g. decode-thread priority/affinity tuning at runtime
- [ ] Confirm behavior difference audible/visible: cutscene stutter gone,
      CPU spike during cutscenes reduced

---

## 3. Secondary targets (minor, safe optimizations)

| Target | Why | Reference |
|---|---|---|
| CPU thread behavior at runtime | The notorious 90–100% CPU load is currently fixed only by a static `user.cfg` (GstRender thread caps). A runtime equivalent could adapt to the machine instead of a static config | `Octanium91/NFS_Heat_CPU_Load_FIX` — https://github.com/Octanium91/NFS_Heat_CPU_Load_FIX (286★) |
| Frostbite dev console unlock | Exposes live engine variables = tunables we (and users) can tweak without rebuilding the DLL | Nexus mod 748 "Frostbite Console Unlocker" — https://www.nexusmods.com/needforspeedheat/mods/748 (dxgi.dll proxy) |
| TAA replacement (stretch goal) | DX11 TAA pass hook → DLSS/DLAA = perf + quality on weak GPUs (RTX 3050 4GB!) | `TheWeaklessOne/nfs-heat-dlss` — https://github.com/TheWeaklessOne/nfs-heat-dlss |
| MinHook function detours | The proven x64 hooking lib for this game | `tomreason/nfsheatvr` — https://github.com/tomreason/nfsheatvr (MinHook v1.3.4, pins exe 1.0.60.7040 / Steam build 10351341) |

**Explicitly NOT targets:** FPS cap removal (PC version has no cap), Denuvo
anything (never touch), network/multiplayer behavior changes.

---

## 4. Windows side

- Standard proxy-DLL load: `dxgi.dll` (forwarding proxy) or `dinput8.dll`
  beside the exe — Windows DLL search order pulls it in at startup
- Forwarding pattern: forward every export to the real system DLL via
  `GetProcAddress` — template in `VelocityPulse/NFSHeatMods`
  (https://github.com/VelocityPulse/NFSHeatMods, MinGW C++ source in-repo)
- Build validation: sig-scan at runtime, refuse to load on unexpected exe
  (EA stopped updating Heat June 2020 → exe is stable: 1.0.60.7040 /
  Steam build 10351341)
- Tooling: x64dbg, Ghidra, MinGW or MSVC, MinHook v1.3.x
- Caveats: one mod per proxy-DLL name (conflicts with ReShade/overlays/
  DLSS mods); AV false positives on homemade proxies are common

---

## 5. Linux / Proton side

**Same binary, same load mechanism** — Proton runs the Windows exe, which
loads our proxy DLL exactly like on Windows. No Linux-specific build needed.
What changes is the surrounding performance environment:

- [x] **`sudo sysctl kernel.split_lock_mitigate=0`** — disables the kernel's
  split-lock mitigation; on Alder Lake+ CPUs this alone can **double**
  Proton game performance (the kernel serializes split-lock accesses
  otherwise; games trigger them constantly). Add to boot params or a
  tuned profile, not just per-session
- [ ] Verify which Proton build runs Heat best (ProtonGE vs stock; DX11
  game → runs through DXVK → Vulkan)
- [ ] Test our DLL loads under Proton (check the log file gets written!)
- [ ] `PROTON_ENABLE_ESYNC/FSYNC`/ntsync settings worth an A/B test
- [ ] Optional stack: gamemoderun, MangoHud for before/after numbers
- [ ] CPU-affinity experiments: Heat's thread storm vs `taskset`/cgroups —
      maybe the DLL exposes affinity hints per-thread (STRETCH)

**Docs to pull into the research task:** ProtonDB reports for NFS Heat,
DXVK HUD numbers, split_lock_mitigate upstream kernel docs.

---

## 6. Safety & validation checklist

- [ ] Zero anti-cheat risk confirmed (Heat: no EAC/BattlEye/Denuvo AC; abandoned June 2020)
- [ ] Denuvo DRM present on Steam build — NEVER touch/bypass; proxy mods don't interact with it
- [ ] Sig-scan in RUNTIME memory only (Denuvo packs the exe; static offsets lie)
- [ ] Log every patch: address, original bytes, new bytes, build hash
- [ ] Kill-switch: env var `HEATOPT_DISABLE=1` skips all patches (load-only mode)
- [ ] Before/after benchmark protocol: same track, same settings, N runs,
      record avg/1% lows on Windows + Proton (CapFrameX / MangoHud)

---

## 7. Naming (family: Steamtimizer, Arktimizer, ...?)

| Candidate | Notes |
|---|---|
| **Heattimizer** ★ recommended | Matches the family pattern perfectly; instantly reads as "Heat optimizer" |
| HeatMaximizer | More aggressive tone |
| NFS-timizer | Generic, weaker brand |
| HeatoDeo | 😹 joke tier |
| Speedtimizer | Conflicts with the general Steam one |

**Recommendation: `Heattimizer`** — repo `CyrixJD115/Heattimizer`,
log file `Heattimizer.log`, env kill-switch `HEATTIMIZER_DISABLE=1`.

---

## 8. Reference library (all verified live 2026-12-10)

- Frosty Tool Suite (asset layer; CC BY-NC-ND — do not fork):
  https://github.com/CadeEvs/FrostyToolsuite
- Proxy DLL + modding research: https://github.com/VelocityPulse/NFSHeatMods
- Cutscene decode DLL fix: https://github.com/NorthLantern/Need-for-Speed-Heat-CG-Fix
- MinHook runtime injection: https://github.com/tomreason/nfsheatvr
- DLSS via TAA hook: https://github.com/TheWeaklessOne/nfs-heat-dlss
- Memory sig-scan tool: https://github.com/x0reaxeax/nfsheat-hshifter
- Steam/EA ModData injector (layout docs): https://github.com/zetxxs/nfs-heat-mod-injector
- CPU load fix (user.cfg): https://github.com/Octanium91/NFS_Heat_CPU_Load_FIX
- Processor config GUI: https://github.com/mshortt96/NFS-Heat-Processor-Config-Fix
- Dev console unlocker: https://www.nexusmods.com/needforspeedheat/mods/748
- UNITE Heat overhaul: https://nfsmods.xyz/mod/2106
- PCGamingWiki known issues: https://www.pcgamingwiki.com/wiki/Need_for_Speed_Heat
- MinHook: https://github.com/TsudaKageyu/minhook

*— end of brief —*
