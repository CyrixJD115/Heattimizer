#!/usr/bin/env bash
# Runs Heattimizer's test executables under a local Wine.
#
#   tests/run_wine_tests.sh [build-dir] [--inspect <path to NeedForSpeedHeat.exe>]
#
# How it stays out of your way:
#   * private Wine prefix (HT_WINEPREFIX, default under ~/.cache/heattimizer/)
#     with DISPLAY and WAYLAND_DISPLAY removed, so no window can ever appear;
#   * the game's own Proton prefix and ~/.wine are never touched;
#   * the game is never launched. With --inspect its exe is opened read-only so
#     build detection can be checked against the real file.
#
# Exit codes: 0 all passed, 1 a check failed, 77 Wine is not installed.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build/mingw-release"
INSPECT=""
while (( $# )); do
  case "$1" in
    --inspect) INSPECT="${2:?--inspect needs a path}"; shift 2 ;;
    -h|--help) sed -n '2,15p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) BUILD_DIR="$1"; shift ;;
  esac
done

WINE="${WINE_BINARY:-wine}"
if ! command -v "$WINE" >/dev/null 2>&1; then
  echo "SKIP: '$WINE' is not installed (pacman -S wine)."
  exit 77
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "SKIP: python3 is not installed."
  exit 77
fi

DLL="$BUILD_DIR/dist/dxgi.dll"
INI="$BUILD_DIR/dist/Heattimizer.ini"
SELFTEST="$BUILD_DIR/tests/ht_selftest.exe"
PROXYTEST="$BUILD_DIR/tests/ht_proxytest.exe"
for file in "$DLL" "$INI" "$SELFTEST" "$PROXYTEST"; do
  if [[ ! -f "$file" ]]; then
    echo "not built: $file (run: cmake --build --preset mingw-release)" >&2
    exit 1
  fi
done

PREFIX="${HT_WINEPREFIX:-${XDG_CACHE_HOME:-$HOME/.cache}/heattimizer/wineprefix}"
mkdir -p "$PREFIX"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/heattimizer-tests.XXXXXX")"
WINE_DIR="$(cd "$(dirname "$(command -v "$WINE")")" && pwd)"
WINESERVER="$WINE_DIR/wineserver"
if [[ ! -x "$WINESERVER" ]]; then WINESERVER="wineserver"; fi

FAILURES=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAILURES=$((FAILURES + 1)); }
# expect <description> <file> <fixed string>
expect() {
  if grep -q -F -- "$3" "$2"; then pass "$1"; else fail "$1 (no '$3' in $(basename "$2"))"; fi
}
# deny <description> <file> <fixed string>
deny() {
  if grep -q -F -- "$3" "$2"; then fail "$1 ('$3' found)"; else pass "$1"; fi
}
# Z:\<unix path>
win() { printf 'Z:%s' "${1//\//\\}"; }

EXTRA_ENV=()
# run <unix cwd> <program and args...>  (stdout+stderr go to stdout)
run() {
  local dir="$1"; shift
  ( cd "$dir" && env -u DISPLAY -u WAYLAND_DISPLAY ${EXTRA_ENV[@]+"${EXTRA_ENV[@]}"} \
      WINEPREFIX="$PREFIX" WINEDEBUG="${WINEDEBUG:--all}" \
      WINEDLLOVERRIDES="${WINEDLLOVERRIDES:+$WINEDLLOVERRIDES;}mscoree,mshtml=;winemenubuilder.exe=d" \
      timeout "${HT_WINE_TIMEOUT:-180}" "$WINE" "$@" )
}
cleanup() {
  WINEPREFIX="$PREFIX" "$WINESERVER" -k >/dev/null 2>&1 || true
  rm -rf "$WORK"
}
trap cleanup EXIT

echo "== static checks on the proxy"
python3 "$ROOT/tests/check_binary.py" "$DLL"

echo "== Wine prefix: $PREFIX (headless)"
mkdir -p "$WORK/selftest"
cp "$SELFTEST" "$WORK/selftest/"
BOOT_OUT="$WORK/boot.out"
if ! run "$WORK/selftest" wineboot --init > "$BOOT_OUT" 2>&1; then
  echo "wineboot failed:"; cat "$BOOT_OUT"; exit 1
fi

echo "== unit tests: ht_selftest.exe unit"
UNIT="$WORK/selftest/unit.out"
run "$WORK/selftest" ./ht_selftest.exe unit > "$UNIT" 2>&1 || true
PASSED="$(grep -c '^PASS' "$UNIT" || true)"
if grep -q '^PASS: 0 failure(s)' "$UNIT"; then
  pass "ht_selftest: all $PASSED checks"
else
  fail "ht_selftest (see below)"
  grep -E '^[0-9]{2}:|^FAIL' "$UNIT" | grep -B3 '^FAIL' || true
fi

echo "== whole-file SHA-256 against sha256sum"
head -c 2500000 /dev/urandom > "$WORK/selftest/fixture.bin"
EXPECTED="$(sha256sum "$WORK/selftest/fixture.bin" | cut -d' ' -f1)"
HASH_OUT="$WORK/selftest/hash.out"
run "$WORK/selftest" ./ht_selftest.exe sha-file "$(win "$WORK/selftest/fixture.bin")" "$EXPECTED" > "$HASH_OUT" 2>&1 || true
if grep -q '^PASS sha256: whole file matches sha256sum' "$HASH_OUT"; then
  pass "sha256: a 2.5 MB file hashed by the DLL's own code equals sha256sum"
else
  fail "sha256: whole-file hash"; cat "$HASH_OUT"
fi

# A stand-in for a Steam library. ht_proxytest.exe carries a 1.0.60.7040 version
# resource, so renamed to NeedForSpeedHeat.exe it looks like the game to the proxy.
# <name> [with-proxy]
stage_library() {
  GAME_DIR="$WORK/$1/steamapps/common/Need for Speed Heat"
  mkdir -p "$GAME_DIR"
  cat > "$WORK/$1/steamapps/appmanifest_1222680.acf" <<'EOF'
"AppState"
{
	"appid"		"1222680"
	"buildid"		"10351341"
	"installdir"		"Need for Speed Heat"
}
EOF
  cp "$PROXYTEST" "$GAME_DIR/NeedForSpeedHeat.exe"
  if [[ "${2:-}" == "proxy" ]]; then cp "$DLL" "$GAME_DIR/dxgi.dll"; fi
}
GRAPHICS='^RESULT (factory1_hr|enum_adapters_hr|adapter=|d3d11_hr)'
LOG=""

echo "== the proxy under the loader"
stage_library control                       # exactly the same exe, no dxgi.dll
CONTROL_OUT="$WORK/control.out"
EXTRA_ENV=("SteamAppId=1222680")
run "$GAME_DIR" ./NeedForSpeedHeat.exe > "$CONTROL_OUT" 2>&1 || true

stage_library target proxy
TARGET_OUT="$WORK/target.out"
LOG="$GAME_DIR/Heattimizer.log"
run "$GAME_DIR" ./NeedForSpeedHeat.exe > "$TARGET_OUT" 2>&1 || true

CONTROL_HR="$(grep -E -o 'RESULT factory1_hr=0x[0-9a-f]+' "$CONTROL_OUT" | cut -d= -f2 || true)"
if [[ -z "$CONTROL_HR" ]]; then
  fail "control run produced no factory result: Wine's own dxgi.dll did not answer"
  cat "$CONTROL_OUT"
elif [[ "$CONTROL_HR" == "0x80004001" ]]; then
  fail "inconclusive: the control already returns E_NOTIMPL, which is also the stub's value"
else
  if diff <(grep -E "$GRAPHICS" "$CONTROL_OUT") <(grep -E "$GRAPHICS" "$TARGET_OUT") > "$WORK/graphics.diff"; then
    pass "proxy is transparent: DXGI and D3D11 results identical with and without it"
  else
    fail "proxy changed the DXGI/D3D11 results:"; cat "$WORK/graphics.diff"
  fi
  grep -q -F "RESULT factory1_hr=$CONTROL_HR" "$TARGET_OUT" \
    && pass "CreateDXGIFactory1 reached the real dxgi.dll through the proxy (hr=$CONTROL_HR, not a stub)" \
    || fail "CreateDXGIFactory1 did not reach the real dxgi.dll"
fi

expect "control: no proxy loaded" "$CONTROL_OUT" "RESULT proxy_loaded=0"
deny   "control: only the system dxgi.dll is loaded" "$CONTROL_OUT" "RESULT dxgi_module_1="
expect "target: proxy loaded from the application directory" "$TARGET_OUT" "RESULT proxy_loaded=1"
expect "target: all 22 exports resolve through the proxy" "$TARGET_OUT" "RESULT exports_missing=0"
if grep -E -q 'RESULT dxgi_module_1=.*\\windows\\system32\\dxgi\.dll' "$TARGET_OUT"; then
  pass "target: the real dxgi.dll behind the proxy is the system32 one"
else
  fail "target: second dxgi.dll is not the system32 one: $(grep -E 'RESULT dxgi_module_1=' "$TARGET_OUT" || echo none)"
fi

if [[ -f "$LOG" ]]; then
  pass "Heattimizer.log is written beside the exe"
else
  fail "Heattimizer.log was not written"
fi
# Version and milestone come from the sources, so a bump needs no edit here.
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HT_VERSION="$(sed -n 's/^    VERSION \([0-9.]*\)$/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
HT_MILESTONE="$(sed -n 's/^#define HEATTIMIZER_MILESTONE *"\(.*\)"$/\1/p' "$ROOT/src/version.h.in")"
expect "log: names the mod build" "$LOG" "=== Heattimizer $HT_VERSION ($HT_MILESTONE)"
expect "log: reports the Wine host" "$LOG" "host            : Wine"
expect "log: reports the Steam app id from the environment" "$LOG" "appid=1222680"
expect "log: bound exports to the system DLL" "$LOG" "22 exports"
expect "log: announces default config" "$LOG" "no Heattimizer.ini next to the exe - using defaults"
expect "log: file version from the VERSIONINFO resource" "$LOG" "build.version    : 1.0.60.7040"
expect "log: Steam build id from appmanifest_1222680.acf" "$LOG" "buildid=10351341"
expect "log: an unknown build is reported as such" "$LOG" "build.verdict    : UNKNOWN"
expect "log: MinHook initialised and idle" "$LOG" "minhook         : v1.3.4 initialised (idle) - no hooks created"
expect "log: CutsceneDecode refuses an unknown build" "$LOG" "patch.cutscene  : UNSUPPORTED - this is not the validated build"
expect "log: final state ACTIVE, nothing patched" "$LOG" "FINAL STATE: ACTIVE - 0 patches applied (CutsceneDecode: UNSUPPORTED)"
deny   "log: no patch is claimed" "$LOG" "APPLIED"

echo "== kill-switch, config, log rotation"
EXTRA_ENV=("SteamAppId=1222680" "HEATTIMIZER_DISABLE=1")
rm -f "$LOG"
run "$GAME_DIR" ./NeedForSpeedHeat.exe > "$WORK/env-off.out" 2>&1 || true
expect "HEATTIMIZER_DISABLE=1: DISABLED by kill-switch" "$LOG" "FINAL STATE: DISABLED (kill-switch HEATTIMIZER_DISABLE=1)"
expect "HEATTIMIZER_DISABLE=1: still identifies the build" "$LOG" "build.version    : 1.0.60.7040"
expect "HEATTIMIZER_DISABLE=1: skips hashing" "$LOG" "build.hash       : skipped"
expect "HEATTIMIZER_DISABLE=1: verdict left unverified" "$LOG" "build.verdict    : UNVERIFIED"
deny   "HEATTIMIZER_DISABLE=1: MinHook is not initialised" "$LOG" "initialised (idle)"
EXTRA_ENV=("SteamAppId=1222680")

sed -e 's/^Enabled=1$/Enabled=0/' -e 's/^LogLevel=info$/LogLevel=debug/' \
    -e 's/^CutsceneDecode=1$/CutsceneDecode=0/' -e 's/^DevConsole=0$/DevConsole=yes/' \
    "$INI" > "$GAME_DIR/Heattimizer.ini"
run "$GAME_DIR" ./NeedForSpeedHeat.exe > "$WORK/ini-off.out" 2>&1 || true
expect "Enabled=0: DISABLED by Heattimizer.ini" "$LOG" "FINAL STATE: DISABLED (Heattimizer.ini [General] Enabled=0)"
expect "Enabled=0: [General] values echoed" "$LOG" "Enabled=0 LogLevel=debug BuildHash=fingerprint"
expect "Enabled=0: [Patches] switches echoed" "$LOG" "switches CutsceneDecode=0 CpuThreads=1 DevConsole=1 Dlss=0"
rm -f "$GAME_DIR/Heattimizer.ini"
PREV="$GAME_DIR/Heattimizer.prev.log"
if [[ -f "$PREV" ]] && grep -q -F "kill-switch HEATTIMIZER_DISABLE=1" "$PREV"; then
  pass "log rotation: the previous run survives as Heattimizer.prev.log"
else
  fail "log rotation: Heattimizer.prev.log does not hold the previous run"
fi

echo "== exports the system dxgi.dll does not have"
STUBS="$(grep -F 'return E_NOTIMPL): ' "$LOG" | sed 's/.*return E_NOTIMPL): //' || true)"
if [[ -n "$STUBS" ]]; then
  FIRST_STUB="${STUBS%% *}"
  run "$GAME_DIR" ./NeedForSpeedHeat.exe --call-stub "$FIRST_STUB" > "$WORK/stub.out" 2>&1 || true
  expect "unbound export '$FIRST_STUB' answers E_NOTIMPL instead of crashing" "$WORK/stub.out" "RESULT stub_hr=0x80004001"
else
  echo "   (this system's dxgi.dll has every export; nothing to stub)"
fi

echo "== processes that are not the game"
mkdir -p "$WORK/foreign"
cp "$DLL" "$WORK/foreign/dxgi.dll"
cp "$PROXYTEST" "$WORK/foreign/proxytest.exe"
run "$WORK/foreign" ./proxytest.exe > "$WORK/foreign.out" 2>&1 || true
expect "foreign exe: still gets every export" "$WORK/foreign.out" "RESULT exports_missing=0"
expect "foreign exe: gets a pass-through note" "$WORK/foreign/Heattimizer.other.log" "proxytest.exe: not NeedForSpeedHeat.exe - forwarding only"
if [[ -e "$WORK/foreign/Heattimizer.log" ]]; then
  fail "foreign exe: Heattimizer.log must not exist"
else
  pass "foreign exe: never creates Heattimizer.log"
fi

# NeedForSpeedHeatTrial.exe ships in the very same folder as the game.
cp "$PROXYTEST" "$WORK/foreign/NeedForSpeedHeatTrial.exe"
run "$WORK/foreign" ./NeedForSpeedHeatTrial.exe > "$WORK/trial.out" 2>&1 || true
expect "NeedForSpeedHeatTrial.exe: pass-through, not the game" \
  "$WORK/foreign/Heattimizer.other.log" "NeedForSpeedHeatTrial.exe: not NeedForSpeedHeat.exe - forwarding only"

if [[ -n "$INSPECT" ]]; then
  echo "== build detection on the real exe, read-only: $INSPECT"
  REAL="$(readlink -f "$INSPECT")"
  if [[ ! -f "$REAL" ]]; then
    fail "--inspect: no such file: $INSPECT"
  else
    INSPECT_OUT="$WORK/inspect.out"
    run "$WORK/selftest" ./ht_selftest.exe inspect "$(win "$REAL")" > "$INSPECT_OUT" 2>&1 || true
    grep -E 'build\.' "$INSPECT_OUT" | sed 's/^[0-9:.]* //' || true
    expect "real exe: file version 1.0.60.7040" "$INSPECT_OUT" "build.version    : 1.0.60.7040"
    expect "real exe: Steam build id 10351341" "$INSPECT_OUT" "buildid=10351341"
    expect "real exe: recognised as the validated build" "$INSPECT_OUT" "build.verdict    : KNOWN"
    if command -v sha256sum >/dev/null 2>&1; then
      expect "real exe: whole-file SHA-256 equals sha256sum" "$INSPECT_OUT" "$(sha256sum "$REAL" | cut -d' ' -f1)"
    fi
  fi
fi

echo
if (( FAILURES )); then
  echo "RESULT: $FAILURES check(s) FAILED"
  exit 1
fi
echo "RESULT: all checks passed"
