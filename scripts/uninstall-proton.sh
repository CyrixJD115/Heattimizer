#!/usr/bin/env bash
# Removes Heattimizer from the Need for Speed Heat folder.
#
#   scripts/uninstall-proton.sh [--game-dir DIR] [--purge]
#
# Only ever deletes a dxgi.dll that carries the Heattimizer marker. A dxgi.dll
# belonging to another mod is left alone, and a dxgi.dll.bak created by
# install-proton.sh is put back. --purge also removes Heattimizer.ini and the
# Heattimizer log files. Quit the game first.
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

GAME_DIR=""
PURGE=0
while (( $# )); do
  case "$1" in
    --game-dir) GAME_DIR="${2:?--game-dir needs a path}"; shift 2 ;;
    --purge) PURGE=1; shift ;;
    -h|--help) sed -n '2,10p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) heattimizer_die "unknown argument: $1 (try --help)" ;;
  esac
done

heattimizer_resolve_game_dir "$GAME_DIR"
heattimizer_game_running && heattimizer_die "Need for Speed Heat is running; quit it first"

TARGET="$GAME_DIR/dxgi.dll"
BACKUP="$GAME_DIR/dxgi.dll.bak"
if heattimizer_is_our_dll "$TARGET"; then
  rm -f "$TARGET"
  echo "removed dxgi.dll (Heattimizer)"
elif [[ -e "$TARGET" ]]; then
  echo "dxgi.dll is not Heattimizer's - left untouched"
else
  echo "no Heattimizer dxgi.dll found - nothing to remove"
fi

if [[ -e "$BACKUP" ]]; then
  if [[ -e "$TARGET" ]]; then
    echo "leaving dxgi.dll.bak in place because a dxgi.dll is present"
  else
    mv "$BACKUP" "$TARGET"
    echo "restored the dxgi.dll that was set aside at install time"
  fi
fi

if (( PURGE )); then
  rm -f "$GAME_DIR/Heattimizer.ini" "$GAME_DIR/Heattimizer.log" \
        "$GAME_DIR/Heattimizer.prev.log" "$GAME_DIR/Heattimizer.other.log"
  echo "removed Heattimizer.ini and the Heattimizer logs"
fi
echo "done: $GAME_DIR"
