#!/usr/bin/env bash
# Shared helpers for install-proton.sh and uninstall-proton.sh. Source it:
#   source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

HEATTIMIZER_EXE="NeedForSpeedHeat.exe"
HEATTIMIZER_APPID="1222680"
# Baked into every Heattimizer dxgi.dll. It is what tells our DLL apart from any
# other dxgi.dll (ReShade, another mod, ...), so nothing else is ever replaced
# or deleted.
HEATTIMIZER_MARKER="HEATTIMIZER_PROXY_MARKER/"

heattimizer_die() {
  echo "error: $*" >&2
  exit 1
}

heattimizer_is_our_dll() {
  [[ -f "$1" ]] && grep -q -a -F -- "$HEATTIMIZER_MARKER" "$1"
}

heattimizer_game_running() {
  # comm is cut to 15 characters: "NeedForSpeedHea".
  ps -eo comm= | grep -qx 'NeedForSpeedHea'
}

# Prints the absolute path of every Steam library folder that holds the game
# (normally exactly one), or nothing. Reads libraryfolders.vdf and the game's
# appmanifest, so it also finds the game on a secondary library or Flatpak
# Steam.
heattimizer_game_dirs() {
  local roots=("$HOME/.local/share/Steam" "$HOME/.steam/steam"
               "${XDG_DATA_HOME:-$HOME/.local/share}/Steam"
               "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam")
  local libraries=() root library manifest installdir dir
  for root in "${roots[@]}"; do
    [[ -r "$root/steamapps/libraryfolders.vdf" ]] || continue
    libraries+=("$root")
    while IFS= read -r library; do
      libraries+=("$library")
    done < <(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' \
              "$root/steamapps/libraryfolders.vdf")
  done
  for library in "${libraries[@]}"; do
    manifest="$library/steamapps/appmanifest_${HEATTIMIZER_APPID}.acf"
    installdir=""
    if [[ -r "$manifest" ]]; then
      installdir="$(sed -n '/^[[:space:]]*"installdir"/{s/^[[:space:]]*"installdir"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p;q}' \
                   "$manifest")"
    fi
    [[ -n "$installdir" ]] || installdir="Need for Speed Heat"
    dir="$library/steamapps/common/$installdir"
    [[ -f "$dir/$HEATTIMIZER_EXE" ]] || continue
    (cd "$dir" && pwd -P)
  done | sort -u
}

# Resolves the game folder from --game-dir or by detection. Sets GAME_DIR.
#   heattimizer_resolve_game_dir "<value of --game-dir or empty>"
heattimizer_resolve_game_dir() {
  if [[ -n "$1" ]]; then
    [[ -d "$1" ]] || heattimizer_die "not a directory: $1"
    [[ -f "$1/$HEATTIMIZER_EXE" ]] || heattimizer_die "no $HEATTIMIZER_EXE in $1"
    GAME_DIR="$(cd "$1" && pwd -P)"
    return
  fi
  local found=()
  mapfile -t found < <(heattimizer_game_dirs)
  (( ${#found[@]} == 1 )) && { GAME_DIR="${found[0]}"; return; }
  if (( ${#found[@]} == 0 )); then
    heattimizer_die "could not find the game. Pass the folder that holds $HEATTIMIZER_EXE: --game-dir <path>"
  fi
  heattimizer_die "the game is installed in more than one library; pass the one you play: --game-dir <path>"
}
