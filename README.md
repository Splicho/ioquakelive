<p align="center">
  <img src="misc/openql.png" width="128" alt="OpenQL">
</p>

<h1 align="center">OpenQL</h1>

<p align="center">
  <a href="https://github.com/Splicho/openql/releases/latest"><img src="https://img.shields.io/github/v/release/Splicho/openql?label=version&color=4073FF" alt="Latest version"></a>
  <a href="https://github.com/Splicho/openql/releases"><img src="https://img.shields.io/github/downloads/Splicho/openql/total?label=downloads&color=4073FF" alt="Downloads"></a>
  <a href="https://github.com/Splicho/openql/actions/workflows/build.yml"><img src="https://img.shields.io/github/actions/workflow/status/Splicho/openql/build.yml?branch=main&label=build" alt="Build"></a>
  <a href="COPYING.txt"><img src="https://img.shields.io/badge/license-GPL--2.0-4073FF" alt="License"></a>
</p>

An open-source implementation of Quake Live. It reproduces the last original version of the game (1069) on top of the [ioquake3](https://ioquake3.org/) engine, adding its own improvements while staying compatible with the original game.

The project builds on the work of [Thomas Jones](https://github.com/tjone270/ioquakelive), whose implementation served as the starting point and inspiration for further development.

## How to play

You will need a legitimate copy of [Quake Live](https://store.steampowered.com/app/282440/Quake_Live/). OpenQL does not include the original game files, so it uses the ones from your own installation.

1. Download the latest version from [Releases](https://github.com/Splicho/openql/releases).
2. Extract the files wherever you prefer.
3. Run `openql.x86_64.exe` for the OpenGL renderer, or `openql-vulkan.x86_64.exe` if you prefer Vulkan.

There is no launcher: the engine starts directly and checks for, downloads and applies updates by itself, restarting the game when necessary.

On Windows, the game automatically detects your Quake Live installation and copies `pak00.pk3`. If automatic detection does not work, you can copy it manually into the `baseq3` folder.

## Building from source

The repository uses Git submodules (SDL3, curl, libogg, libvorbis, opus and opusfile), so fetch them first:

```bash
git submodule update --init --recursive
```

The launcher is no longer part of the project, so no CMake/Ninja setup is required for the game itself beyond building SDL3 below.

### Windows

Requirements:

- Visual Studio 2022 or later with the **Desktop development with C++** workload.
- Windows 10 or 11 SDK.

Run the commands from a **Developer PowerShell for Visual Studio**:

```powershell
# Visual Studio 2022 (v143 toolset)
msbuild misc\msvc\openql.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143

# Visual Studio 2026 (v145 toolset, as used by CI)
msbuild misc\msvc\openql.sln /p:Configuration=Release /p:Platform=x64
```

The binaries are written to `build\Release\x64\`.

### Linux

Install the dependencies used by CI:

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build \
  libfreetype-dev libogg-dev libvorbis-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev \
  libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev libdrm-dev libgbm-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libibus-1.0-dev
```

Build SDL3 from the submodule and then the game:

```bash
cmake -S code/SDL3 -B build/SDL3 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" -DCMAKE_INSTALL_LIBDIR=lib \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3
cmake --install build/SDL3

export PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig"
make release -j"$(nproc)"
```

The binaries are written to `build/release-linux-<arch>/`.

#### Fedora

Fedora ships SDL3, so it does not have to be built from the submodule:

```bash
sudo dnf install git gcc make zip python3 SDL3 libogg-devel libglvnd-devel libX11-devel

CFLAGS="-fpermissive" make release -j"$(nproc)" \
  SDL_CFLAGS="-I$PWD/code/SDL3/include" SDL_LIBS="/usr/lib64/libSDL3.so.0"
```

`-fpermissive` is needed with GCC 14 and later, which reject code that older compilers only warn about.

### macOS

On an Apple Silicon Mac, `install-macos.sh` builds the game with the OpenGL renderers and installs `openql.app` into `/Applications`. It needs the Xcode Command Line Tools, `cmake` and `pkgconf` (`brew install cmake pkgconf`).

```bash
./install-macos.sh
```

Then copy `pak00.pk3` and `bin.pk3` from a Quake Live installation into `/Applications/baseq3`.

To build by hand instead:

```bash
brew install freetype libogg libvorbis

cmake -S code/SDL3 -B build/SDL3 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3 -j"$(sysctl -n hw.logicalcpu)"
cmake --install build/SDL3

export PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig"
make release USE_LOCAL_HEADERS=0 ARCH=arm64 -j"$(sysctl -n hw.logicalcpu)"
```

The binaries are written to `build/release-darwin-arm64/`.

macOS stops at OpenGL 4.1 core, so in the OpenGL 2 renderer:

- `cg_smoke 2` (volumetric smoke) needs compute shaders (OpenGL 4.3). On macOS it falls back to `cg_smoke 1` (lit particles) and says so in the console. All the other effects (`r_film`, `r_dof`, `r_waterRefraction`, `r_sunShadows`, `r_playerShadows`, `r_depthHaze`, `r_sunShafts`, `r_dlightVolumetric`, `r_shockwave`, `cg_ambientParticles`, `cg_eventFx*`, `cg_gore`, `cg_lightFx`) work.
- `r_smokeStats` shows no GPU time, because Apple's OpenGL has no GPU timestamps. `r_sunShaftsProfile`, `r_dlightVolumetricProfile` and `r_shockwaveProfile` do show GPU times.

The exact commands used by CI, including packaging, are in [`.github/workflows/macos.yml`](.github/workflows/macos.yml).

## Features

- During demo playback or while spectating, run `broadcast status` to see which players are available for a second view. The [local camera guide](tests/broadcast.md) covers split screen, picture-in-picture, transitions and round previews. Both cameras share the original audio listener and the same snapshot data.
- Run `r_effectsStatus` to check which effects are active on your renderer. For example, on OpenGL 2 you can try `cg_smoke 2` for volumetric smoke.
- The menu, app icons and broadcast transitions use Overtake artwork. Set `ui_background retail` to use the original menu background.
- OpenGL, OpenGL 2 and Vulkan renderers, with NVIDIA Reflex and AMD Anti-Lag 2 support in Vulkan.
- Multi-threaded resource loading and uncapped FPS (Fixed footstep sounds).
- Improved demo player.
- No launcher: direct startup and in-game updates.
- Custom crosshair builder under Settings, Crosshair: shapes, thickness, gap, length, outer lines, centre dot, outline, opacity, exact colours, dynamic gap and presets.
- Bunch of QoL improvements, native quake 3 gore, cpma fullbright skins etc.
- `.fx` scripting engine, known from wolfcam/q3mme.
- Motion blur for `video` captures (OpenGL 2): `cl_aviMotionBlur` sets the quality (sub-frames per video frame: 0 off, 4, 8, 16, 32), `cl_aviShutter` the intensity (shutter angle 0-360, 180 is the film look) and `cl_aviShutterWindow` the weighting (0 box, 1 smooth, 2 trail). Works with timescale slow motion; costs one rendered frame per sub-frame, nothing in play.
- `video` pipes its frames straight to ffmpeg (next to the game or in PATH), no AVI on disk. `cl_aviPipeFormat` sets the codec options, e.g. `-c:v h264_nvenc -preset p5 -tune hq -rc vbr -cq 14 -b:v 0 -an` for the GPU encoder; empty keeps libx264 at `cl_videoCrf` with audio. The BT.709 colour conversion and tags stay. Only codec options are accepted (no inputs, filters, maps or paths) and no shell runs, so whoever sets it can only change how the video is encoded.
- Windowless client for unattended renders and tests (Linux): `+set com_headless 1` on the command line draws offscreen at the set size (SDL's offscreen driver, EGL on the GPU, no X11/Wayland window), so nothing shows on the desktop, focus is never taken and dialogs answer themselves (no safe mode prompt). `video`, screenshots and compute effects work as in a window. Without EGL device support, or on other systems, it says so and opens a window.
- New lightning gun beams in the OpenGL 2 renderer, `cg_lightningStyle 15` to `21`: Arc Storm, Plasma Jet, Tesla Helix, Ion Beam, Stepped Leader, Lumen Beam (lights its surroundings) and Neon Filament (HDR energy beams drawn by `r_beamFx`, demo-deterministic; `cg_lightningFxQuality 0` for a lighter version; other renderers draw the classic shaft).
- New rail trails (`cg_railStyle` 3 to 6): Hypersonic, Quantum Spiral, Frozen Lightning and Reality Tear; they last `cg_railTrailTime`, and 3 and 6 also bend the view with `r_shockwave`.
- New console commands: `help <command or cvar>` and `searchconsole`.
- Ray-marched plasma bolts in the OpenGL 2 renderer: `cg_plasmaStyle 3` (goo with gravitational lensing), plus prototype styles 4 star core (a spiked star), 5 electric jelly, 6 liquid mercury (chrome teardrops) and 7 void shard. Each has its own impact. Tune with `r_plasmaQuality`, `r_plasmaLens`, `cg_plasmaTrail` and `cg_plasmaLight`; the other renderers draw sprites. Costs are in [perf.md](perf.md).

## If your antivirus blocks it

OpenQL is a new project and does not have a digital signature yet, so its reputation on Windows is low and your browser or Microsoft Defender may flag it as suspicious. This tends to happen with every new version until more people download it. It is not a virus: the game is open source and every release is built on GitHub from this repository, so always download it from [Releases](https://github.com/Splicho/openql/releases).

1. If your browser blocks the download, choose "Keep".
2. If Windows shows "Windows protected your PC" when you open it, click "More info" and then "Run anyway".
3. If Microsoft Defender removes it, open Windows Security, go to "Protection history", select the warning and choose "Restore". To prevent it from happening again, add the game folder as an exclusion in "Virus & threat protection".

## Acknowledgements

- [scryd1ke](https://github.com/scryd1ke), for his code contributions.
- [mmranni](https://github.com/mmranni), for his testing and reports.

## Credits and license

This project also builds on the work of other developers and open-source projects:

- [ioquakelive by Thomas Jones](https://github.com/tjone270/ioquakelive)
- [ioquake3](https://github.com/ioquake/ioq3)
- [Quake3e](https://github.com/ec-/Quake3e)
- [CPMA](https://playmorepromode.com/)
- [OSP2-BE](https://github.com/scoqx/OSP2-BE)

Quake Live and its assets belong to id Software. The source code of this project is distributed under the GPL v2 license.
