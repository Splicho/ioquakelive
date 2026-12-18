#!/bin/bash
# Run from a separate ioQuakeLive test directory containing the rebuilt files.
set -euo pipefail
umask 077
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
cd "$here"
original=$HOME/Games/ioquakelive
case "$here" in *\"*|*\\*) echo 'Use a directory without quotes or backslashes.' >&2; exit 1;; esac
if [[ "$here" -ef "$original" || ! -x ./ioquakelive-vulkan.x86_64 || ! -f baseq3/pp-test.cfg ]]; then
    echo 'Unpack the complete test build into its own directory.' >&2
    exit 1
fi
if [[ ! -r baseq3/pak00.pk3 && -r "$original/baseq3/pak00.pk3" ]]; then
    ln -s -- "$original/baseq3/pak00.pk3" baseq3/pak00.pk3
fi
if [[ ! -r baseq3/pak00.pk3 ]]; then
    echo 'Place your own Quake Live pak00.pk3 in the test baseq3 directory.' >&2
    exit 1
fi
if [[ ! -e baseq3/qzconfig.cfg && ! -e baseq3/repconfig.cfg && ! -e baseq3/autoexec.cfg ]]; then
    # Seed just the archived settings and binds. Leave the live autoexec alone.
    for file in qzconfig.cfg repconfig.cfg; do
        if [[ -r "$original/baseq3/$file" ]]; then
            cp -- "$original/baseq3/$file" "baseq3/$file"
        else
            touch "baseq3/$file"
        fi
    done
    printf '\n' >>baseq3/qzconfig.cfg
    cat baseq3/pp-test.cfg >>baseq3/qzconfig.cfg
    if ! grep -iqE '^[[:space:]]*bind[[:space:]]+"?F8"?[[:space:]]' baseq3/{qzconfig,repconfig}.cfg; then
        printf '\nbind F8 "ui_plusplus"\n' >>baseq3/repconfig.cfg
    fi
    # Apply initial game options after repconfig has loaded on the first run.
    printf '\nseta cg_deferPlayers 0\nseta cg_drawFPS 4\n' >>baseq3/repconfig.cfg
    printf 'seta cl_checkUpdates 0\n' >baseq3/autoexec.cfg
fi
case "${1:-}" in
    --direct|--practice)
        mode=$1
        shift
        export LD_LIBRARY_PATH="$here${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        game_home=$here
        if [[ $mode == --practice ]]; then
            # The engine archives net_enabled. Keep offline settings out of the
            # multiplayer profile while still reading maps and media from here.
            game_home="$here/practice"
            mkdir -p "$game_home/baseq3"
        fi
        args=(+set fs_basepath "$here" +set fs_homepath "$game_home" +set cl_checkUpdates 0 +set com_steamPrompt 0)
        if [[ $mode == --practice ]]; then
            args+=(+set net_enabled 0 +map campgrounds ffa +wait 65 +team free +wait 8 +addbot sarge 2 +addbot ranger 2)
        fi
        exec ./ioquakelive-vulkan.x86_64 "${args[@]}" "$@"
        ;;
    ""|--check) ;;
    *) echo 'Usage: play-pp.sh [--check|--direct|--practice]' >&2; exit 1;;
esac
source_cfg=${XDG_CONFIG_HOME:-$HOME/.config}/ioql-headless/config
if [[ ! -r $source_cfg ]] || ! command -v ioql >/dev/null; then
    echo 'ioql-headless is not configured. Use --direct for a direct launch.' >&2
    exit 1
fi
# Only the launcher sees this short-lived config. Keep its normal session lock.
temp=$(mktemp -d)
trap 'rm -f -- "$temp/ioql-headless/config"; rmdir -- "$temp/ioql-headless" "$temp"' EXIT
mkdir -m 700 "$temp/ioql-headless"
{
    awk '$1 != "game"' "$source_cfg"
    printf 'game "%s"\n' "$here"
} > "$temp/ioql-headless/config"
XDG_CONFIG_HOME="$temp" ioql "$@"
