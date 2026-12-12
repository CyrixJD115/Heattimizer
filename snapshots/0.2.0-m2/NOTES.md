# Heattimizer 0.2.0 (M2) - working build, snapshot of 2026-12-10

`dxgi.dll` + `Heattimizer.ini`: the build installed and verified in the real
game (Need for Speed Heat, Steam build 10351341, Proton - Experimental).

Verified in the real game on 2026-12-10:
- Loads from the game folder, forwards dxgi.dll to the system DLL (M1).
- Kill-switch `HEATTIMIZER_DISABLE=1` and `Enabled=0` do nothing else (M1).
- `CutsceneDecode` finds and patches the split lock of the video decoder;
  the player reports smooth cutscenes at ~115 FPS instead of 40-50.

Not solved: normal play still needs `kernel.split_lock_mitigate=0`
(~60 FPS with it, ~10 FPS without). Seven global atomic stores in the game's
job code cause 99% of the split-lock stalls under mitigation; see STATE.md.

`Heattimizer.ini` here is the normal configuration: profiler off
(`ProfileSeconds=0`). `evidence/` holds the two profiling logs and the
kernel's split-lock reports. The source that produced this binary is in
`heattimizer-0.2.0-src.tar.gz`. Checksums: `SHA256SUMS.txt`.
