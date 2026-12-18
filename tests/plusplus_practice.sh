#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Reproduce the engine archiving net_enabled after --practice without opening a socket.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
export HOME="$tmp/home"
game="$tmp/game"
mkdir -p "$HOME" "$game/baseq3"
cp contrib/plusplus/play-pp.sh "$game/"
touch "$game/baseq3/pak00.pk3" "$game/baseq3/pp-test.cfg"
printf 'seta net_enabled "3"\n' > "$game/baseq3/qzconfig.cfg"
cat > "$game/ioquakelive-vulkan.x86_64" <<'CLIENT'
#!/bin/bash
set -eu
base='' home='' protocol='' marker=''
while (( $# )); do
    if [[ $1 != +set ]]; then shift; continue; fi
    case $2 in
        fs_basepath) base=$3 ;;
        fs_homepath) home=$3 ;;
        net_enabled) protocol=$3 ;;
        test_marker) marker=$3 ;;
    esac
    shift 3
done
[[ $base == "$PWD" && $home == "$EXPECTED" && $marker == passed ]]
if [[ -n $protocol ]]; then
    [[ $protocol == 0 && $home != "$base" ]]
    printf 'seta net_enabled "0"\n' > "$home/baseq3/qzconfig.cfg"
else
    grep -qx 'seta net_enabled "3"' "$home/baseq3/qzconfig.cfg"
fi
CLIENT
chmod +x "$game/ioquakelive-vulkan.x86_64"
for pass in 1 2; do
    EXPECTED="$game/practice" bash "$game/play-pp.sh" --practice +set test_marker passed
    grep -qx 'seta net_enabled "0"' "$game/practice/baseq3/qzconfig.cfg"
    EXPECTED="$game" bash "$game/play-pp.sh" --direct +set test_marker passed
done
echo 'PASS practice keeps archived network settings separate from multiplayer'
