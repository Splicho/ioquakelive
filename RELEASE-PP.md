# ioQuakeLive ++ 2.2.41-pp.1

Community source release · 15 December 2026

The game is based on [Splicho/ioquakelive 2.2.41](https://github.com/Splicho/ioquakelive/commit/1e651172d42378901a3ab569e4d7ce0737ab19fb). The suffix identifies this community package. The engine retains the upstream version number.

## What changed

- **Frame pacing and performance** — Fractional frame deadlines, optional late input, mouse motion batching, deferred Steam callbacks, prediction and renderer optimizations. The FPS display can show frame times and lows.
- **Game settings** — The ++ menu groups performance, networking, player and map options. The Sound, HUD and Crosshair menus include client-side hit feedback, fonts and reticle choices. There are 20 built-in tones and 28 original reticles. Server package restrictions still apply to imported media.
- **Linux** — The optional `ioql` launcher runs the client and a separate native host with independent scheduling settings. `ioql --settings` opens the terminal interface.
- **Windows** — The game includes the ++ changes. The Windows build keeps its own executable and has no dependency on IOQL Headless.

## Choose one source distribution

**Full ZIP.** Extract `ioquakelive-2.2.41-pp.1-source.zip` into a fresh path without spaces. Enter `ioquakelive-2.2.41-pp.1` and build directly. The ZIP contains the patched source, launcher inputs and six game dependency trees.

**Git patch.** Start with a clean clone. The following commands assume the patch and the new clone are in the same parent directory.

```sh
git clone https://github.com/Splicho/ioquakelive.git
cd ioquakelive
git switch -c plusplus-2.2.41 1e651172d42378901a3ab569e4d7ce0737ab19fb
git apply --check ../ioquakelive-2.2.41-pp.1.patch
git apply --index ../ioquakelive-2.2.41-pp.1.patch
git submodule update --init --recursive
```

The patch includes binary diffs for the built-in media and the pinned Linux launcher inputs. It preserves the upstream game submodule pointers. Apply it once to the specified upstream revision.

## Build and test on Linux x86-64

Install GCC, G++, GNU Make, CMake, Ninja, pkg-config, patch, Python 3, zip, and the graphics and audio development headers listed in [README.md](README.md). From the source root run

```sh
JOBS=6 make ioql-test
```

Use `make ioql` to build without the tests. The client, SDL3 and launcher use `-O3 -march=native`. Build on the target CPU. The native host keeps its own upstream flags.

The result is in `build/ioql-release/ioquakelive/`. Follow the [Linux guide](contrib/ioql/README.md) to install it separately. Supply your own Quake Live data. Online play requires Steam and game ownership. No player profile, account or Steam runtime is supplied.

For standalone builds, including Windows, follow [README.md](README.md). See the [settings guide](contrib/plusplus/GUIDE.md) for the seven optional example presets. The automated tests use controlled fixtures. Live multiplayer, hardware-specific performance and Windows runtime behavior need separate testing.

## Source and notices

| Component | Revision or source | Notice |
| --- | --- | --- |
| ioQuakeLive | 2.2.41, commit `1e651172d42378901a3ab569e4d7ce0737ab19fb` | [COPYING.txt](COPYING.txt) |
| [PlusPlus](https://gitlab.com/jcstani/plusplus) | 5.0.1, commit `9f8a3d61484158af37e4d4a120310229ff22652e` | [COPYING.plusplus.txt](COPYING.plusplus.txt) |
| IOQL Headless | 0.1.3, commit `b5cc24066dce6819782abf324fd568fed967c606` | [Launcher](deps/ioql-headless/LICENSE) and [host](deps/ioql-headless/host/LICENSE) |

The bundled launcher sources are the build inputs listed in [headless.sha256](contrib/ioql/headless.sha256). The build applies [frontend.patch](contrib/ioql/frontend.patch) in a temporary directory. SDL3, curl, libogg, libvorbis, Opus and opusfile retain their respective notices in their source directories.
