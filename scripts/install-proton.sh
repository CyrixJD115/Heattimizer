#!/usr/bin/env bash
# Installs Heattimizer into the Need for Speed Heat folder (Steam, Proton).
#
#   scripts/install-proton.sh [--build-dir DIR] [--game-dir DIR]
#
# Copies dist/dxgi.dll and, when there is none yet, dist/Heattimizer.ini next to
# NeedForSpeedHeat.exe. The DLL belongs in the game's install folder
# (steamapps/common/Need for Speed Heat), not in the Proton prefix under
# compatdata: that is where the loader looks first. Another mod's dxgi.dll is
# never overwritten - it is set aside as dxgi.dll.bak. Quit the game first.
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build/mingw-release"
GAME_DIR=""
while (( $# )); do
  case "$1" in
    --build-dir) BUILD_DIR="${2:?--build-dir needs a path}"; shift 2 ;;
    --game-dir) GAME_DIR="${2:?--game-dir needs a path}"; shift 2 ;;
    -h|--help) sed -n '2,10p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) heattimizer_die "unknown argument: $1 (try --help)" ;;
  esac
done

DLL="$BUILD_DIR/dist/dxgi.dll"
INI="$BUILD_DIR/dist/Heattimizer.ini"
[[ -f "$DLL" && -f "$INI" ]] || heattimizer_die "nothing built in $BUILD_DIR/dist (run: cmake --preset mingw-release && cmake --build --preset mingw-release)"
heattimizer_is_our_dll "$DLL" || heattimizer_die "$DLL is not a Heattimizer build"
heattimizer_resolve_game_dir "$GAME_DIR"
heattimizer_game_running && heattimizer_die "Need for Speed Heat is running; quit it first"

TARGET="$GAME_DIR/dxgi.dll"
if [[ -e "$TARGET" ]] && ! heattimizer_is_our_dll "$TARGET"; then
  [[ -e "$GAME_DIR/dxgi.dll.bak" ]] && heattimizer_die \
    "$TARGET belongs to another mod and a dxgi.dll.bak already exists. Remove or rename the .bak, then rerun."
  mv "$TARGET" "$GAME_DIR/dxgi.dll.bak"
  echo "note: another mod's dxgi.dll was set aside as dxgi.dll.bak (that mod is now off)."
fi

# rm first: a stale symbolic link would otherwise be written through.
rm -f "$TARGET"
cp "$DLL" "$TARGET"
[[ "$(sha256sum < "$DLL")" == "$(sha256sum < "$TARGET")" ]] \
  || heattimizer_die "copy of dxgi.dll does not match the build"

if [[ -e "$GAME_DIR/Heattimizer.ini" ]]; then
  echo "keeping the existing Heattimizer.ini"
else
  cp "$INI" "$GAME_DIR/Heattimizer.ini"
fi

echo "installed into: $GAME_DIR"
echo "  dxgi.dll          $(sha256sum < "$TARGET" | cut -c1-16)...  ($(stat -c %s "$TARGET") bytes)"
echo "  Heattimizer.ini"
echo
echo "Next: launch the game from Steam, then check the log:"
echo "  cat \"$GAME_DIR/Heattimizer.log\""
echo "Its last line states the final state and how many patches were applied."
