#!/bin/bash
# Build ioquakelive from this checkout and install ioquakelive.app into /Applications.
# For Apple Silicon Macs. Needs the Xcode Command Line Tools, cmake and pkg-config.
# The Vulkan renderer is not built, and the app is signed ad hoc.
set -euo pipefail

ARCH="arm64"
APP="/Applications/ioquakelive.app"
DATA="/Applications/baseq3"

die() { echo "ERROR: $*" >&2; exit 1; }
step() { printf '\n==> %s\n' "$*"; }

[ $# -eq 0 ] || die "this script takes no options"
[ "$(uname -sm)" = "Darwin $ARCH" ] || die "this script is for Apple Silicon Macs"
xcode-select -p >/dev/null 2>&1 || die "Xcode Command Line Tools not found; install them with: xcode-select --install"
for tool in cmake pkg-config; do
	command -v "$tool" >/dev/null || die "$tool not found; install it with: brew install cmake pkgconf"
done
[ -w /Applications ] || die "/Applications is not writable"

cd "$(dirname "$0")"
case "$PWD" in *" "*) die "the Makefile cannot build from a path with spaces: $PWD" ;; esac
B="build/release-darwin-$ARCH"
BUILT_APP="$B/ioquakelive.app"
SDL="$PWD/sdl3-local"
JOBS="$(sysctl -n hw.logicalcpu)"

step "Fetching submodules"
git submodule update --init --recursive

step "Building SDL3"
cmake -S code/SDL3 -B build/SDL3 -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_OSX_ARCHITECTURES="$ARCH" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
	-DCMAKE_INSTALL_PREFIX="$SDL" \
	-DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3 -j"$JOBS"
cmake --install build/SDL3
install_name_tool -id @rpath/libSDL3.0.dylib "$SDL/lib/libSDL3.0.dylib"
codesign --force --sign - "$SDL/lib/libSDL3.0.dylib"

step "Building the game"
PKG_CONFIG_PATH="$SDL/lib/pkgconfig" \
	make release USE_LOCAL_HEADERS=0 ARCH="$ARCH" BUILD_RENDERER_VULKAN=0 -j"$JOBS"

step "Packaging ioquakelive.app"
rm -rf "$BUILT_APP"
cp "$SDL/lib/libSDL3.0.dylib" "$B/"
bash ./make-macosx-app.sh release "$ARCH"

# Packaging edits the binaries, which invalidates their signatures, and Apple Silicon refuses to load unsigned code.
codesign --force --sign - "$BUILT_APP"/Contents/Frameworks/*.dylib "$BUILT_APP"/Contents/MacOS/*.dylib
codesign --force --sign - "$BUILT_APP"

step "Installing $APP"
rm -rf "$APP"
ditto "$BUILT_APP" "$APP"
mkdir -p "$DATA"

for f in pak00.pk3 bin.pk3; do
	[ -e "$DATA/$f" ] || echo "Copy $f from a Quake Live installation into $DATA."
done
