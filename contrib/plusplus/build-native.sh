#!/bin/bash
# Build into the extracted source tree. Never install over an existing game.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
root=$(pwd -P)
case $root in *[[:space:]]*) echo 'Extract to a path without spaces for the game Makefile.' >&2; exit 1;; esac
jobs=${JOBS:-6}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo 'Set JOBS to a positive integer.' >&2; exit 1; }
[[ $(uname -sm) == 'Linux x86_64' ]] || { echo 'This helper targets x86-64 Linux.' >&2; exit 1; }
for name in gcc g++ make cmake ninja pkg-config python3 zip; do
    command -v "$name" >/dev/null || { echo "Missing tool $name" >&2; exit 1; }
done
for dep in SDL3 libogg libvorbis curl opus opusfile; do
    [[ -s code/$dep/CMakeLists.txt || -s code/$dep/configure.ac ]] ||
        { echo "Missing code/$dep. Extract the complete source ZIP or initialize the Git submodules." >&2; exit 1; }
done
prefix="$root/build/native/sdl"
out="$root/build/native/release-linux-x86_64"
dest="$root/pp-linux"
mkdir -p "$root/build/native"
export CC=gcc CXX=g++
flags="-O3 -march=native"
export CFLAGS="$flags" CXXFLAGS="$flags"
echo "Building SDL3 locally with $flags ($jobs jobs)"
cmake -S code/SDL3 -B build/native/sdl-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
  -DCMAKE_C_FLAGS_RELEASE="$flags -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="$flags -DNDEBUG" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF \
  >build/native/sdl.log 2>&1 || { tail -60 build/native/sdl.log; exit 1; }
cmake --build build/native/sdl-build --parallel "$jobs" >>build/native/sdl.log 2>&1 ||
    { tail -60 build/native/sdl.log; exit 1; }
cmake --install build/native/sdl-build >>build/native/sdl.log 2>&1 ||
    { tail -60 build/native/sdl.log; exit 1; }
# Configure the bundled Ogg headers as well. Avoid depending on a system
# /usr/include/ogg/config_types.h accidentally satisfying the include.
cmake -S code/libogg -B build/native/ogg -G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DBUILD_TESTING=OFF >build/native/ogg.log 2>&1 || { tail -40 build/native/ogg.log; exit 1; }
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig"
# Use the environment so make can append its platform, ABI and dependency flags.
# GCC 14+ made some diagnostics in the upstream C renderer hard errors.
if (( $(gcc -dumpversion | cut -d. -f1) >= 14 )); then export CFLAGS="$flags -fpermissive"; fi
echo "Building ioQuakeLive and all three renderers with $CFLAGS"
make -j"$jobs" release V=1 BUILD_DIR=build/native CC=gcc CLIENTBIN=ioquakelive \
  OGG_CFLAGS="-Icode/libogg/include -Ibuild/native/ogg/include" \
  SDL_CFLAGS="-I$prefix/include" SDL_LIBS="-L$prefix/lib -lSDL3" \
  BUILD_RENDERER_OPENGL1=1 BUILD_RENDERER_OPENGL2=1 BUILD_RENDERER_VULKAN=1 \
  >build/native/game.log 2>&1 || {
    grep -E 'error:|undefined reference|Error [0-9]' build/native/game.log | tail -30 || true
    echo 'See build/native/game.log' >&2; exit 1
}
# Do not overwrite configs, game data or imported media on rebuild.
mkdir -p "$dest/baseq3"
for f in ioquakelive.x86_64 ioquakelive-vulkan.x86_64 opengl1x86_64.so opengl2x86_64.so vulkanx86_64.so baseq3/iobin.pk3 baseq3/pak01.pk3; do
    cp "$out/$f" "$dest/$f.new"
    mv -f "$dest/$f.new" "$dest/$f"
done
cp -L "$prefix/lib/libSDL3.so.0" "$dest/libSDL3.so.0.new"
mv -f "$dest/libSDL3.so.0.new" "$dest/libSDL3.so.0"
cp contrib/plusplus/pp-*.cfg "$dest/baseq3/"
cp contrib/plusplus/play-pp.sh "$dest/"
chmod +x "$dest/play-pp.sh" "$dest/"*.x86_64
echo "Built $dest"
echo 'Test with ./pp-linux/play-pp.sh --practice'
