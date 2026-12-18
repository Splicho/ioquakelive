#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compose a standalone release in the build tree. Never copy a live game.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
root=$PWD
src=${IOQL_HEADLESS_SRC:-"$root/deps/ioql-headless"}
output=$root/build/ioql-release
version=$(awk '$1=="#define" && $2=="PRODUCT_VERSION" {gsub(/"/,"",$3); print $3; exit}' code/qcommon/q_shared.h)
[[ $(uname -sm) == 'Linux x86_64' && $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
    { echo "The integrated build requires Linux x86-64 and an ioQuakeLive version." >&2; exit 1; }
for cmd in make g++ patch python3 sha256sum install; do
    command -v "$cmd" >/dev/null || { echo "Missing $cmd" >&2; exit 1; }
done
[[ -f $src/VERSION && $(<"$src/VERSION") == 0.1.3 ]] || {
    echo 'Set IOQL_HEADLESS_SRC to a checkout of ioql-headless v0.1.3 or extract the full source package.' >&2
    exit 1
}
# Refuse a mismatched frontend or host before compiling or running its build.
(cd "$src" && sha256sum -c --quiet "$root/contrib/ioql/headless.sha256")
unset MAKEFLAGS MFLAGS MAKEOVERRIDES
mkdir -p "$root/build"
tmp=$(mktemp -d "$root/build/ioql-stage.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
front="$tmp/frontend"
release="$tmp/release"
game="$release/ioquakelive"
mkdir -p "$front/src" "$front/host/src" "$game"/{baseq3,host,licenses}
# Only the pinned build inputs are staged. No Git metadata, local binaries,
# client libraries, account information or runtime settings are imported.
while read -r digest file; do
    cp -- "$src/$file" "$front/$file"
done <contrib/ioql/headless.sha256
(cd "$front" && sha256sum -c --quiet "$root/contrib/ioql/headless.sha256" &&
    patch -s -p1 --batch --fuzz=0 < "$root/contrib/ioql/frontend.patch")
cp contrib/ioql/bundle.hpp "$front/src/"
echo "Building ioQuakeLive $version with ioql-headless 0.1.3"
g++ -std=c++17 -O3 -march=native -Wall -Wextra -Wpedantic -ffunction-sections -fdata-sections \
    -Wl,--gc-sections '-DIOQL_VERSION="0.1.3"' "-DIOQL_GAME_VERSION=\"$version\"" \
    "$front/src/main.cpp" -o "$game/ioql" -pthread
# Keep the upstream host, runner, and their build settings independent.
make --no-print-directory -C "$front/host" CXX=g++
install -m 755 "$front"/host/{ioql-native-host,run.sh} "$game/host/"
install -m 644 "$front/LICENSE" "$game/licenses/ioql-headless.txt"
install -m 644 "$front/host/LICENSE" "$game/licenses/ioql-host.txt"
bash contrib/plusplus/build-native.sh | sed "/^Test with /d"
install -m 755 pp-linux/{ioquakelive.x86_64,ioquakelive-vulkan.x86_64,libSDL3.so.0,opengl1x86_64.so,opengl2x86_64.so,vulkanx86_64.so} "$game/"
install -m 644 pp-linux/baseq3/{pak01.pk3,iobin.pk3} contrib/plusplus/pp-*.cfg "$game/baseq3/"
install -m 644 COPYING.txt COPYING.plusplus.txt contrib/plusplus/GUIDE.md "$game/"
install -m 644 contrib/ioql/README.md "$game/README.md"
install -m 644 code/SDL3/LICENSE.txt "$game/licenses/SDL3.txt"
for dep in curl libogg libvorbis opus opusfile; do
    install -m 644 "code/$dep/COPYING" "$game/licenses/$dep.txt"
done
(cd "$game" && find . -type f ! -name SHA256SUMS -printf '%P\0' | LC_ALL=C sort -z | xargs -0 sha256sum >SHA256SUMS)
"$game/ioql" --version
# A rebuild may replace a pristine generated release only. Never wipe a
# play directory, a customized build, or the user's only copy of game data.
if [[ -e $output || -L $output ]]; then
    python3 -B - "$output" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, "contrib/ioql")
import verify_release as verify
out = Path(sys.argv[1])
try:
    verify.plain(out)
    verify.bundle_files(out / "ioquakelive")
    verify.require({p.name for p in out.iterdir()} == {"ioquakelive"},
                    "Existing release contains local changes")
except (OSError, ValueError) as exc:
    sys.exit(f"{exc}. Move {out} aside before rebuilding.")
PY
    mv -- "$output" "$tmp/previous"
fi
if ! mv -- "$release" "$output"; then
    if [[ -d $tmp/previous ]]; then mv -- "$tmp/previous" "$output"; fi
    exit 1
fi
echo "Combined release in $output"
