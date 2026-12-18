# ioQuakeLive ++ and IOQL Headless on Linux

One directory contains ioQuakeLive 2.2.41, the ++ game modules and media, Vulkan, OpenGL 1 and 2, SDL3, and a Linux launcher built from IOQL Headless 0.1.3. The launcher supervises the existing host in a separate process. The two processes can use different CPUs and scheduling priorities. The game loop and the Windows build have no launcher dependency.

## Linux launcher

The `./ioql` command starts the game using your saved account and renderer. The `./ioql --settings` command opens the terminal interface. The game directory follows the launcher, so you can move the entire directory together. The launcher keeps separate CPU affinity and niceness controls for the host and game.

## New install

Copy the release's entire `ioquakelive` directory into a new, user-writable location. Place your own Quake Live `pak00.pk3` in its `baseq3` directory. Online play requires a supported local Steam installation with a saved sign-in and Quake Live ownership. Use `./ioql --settings` to review scheduling and renderer choices. The bundle locates the game relative to its own executable. Saving settings also sets the shared launcher's game path to this location.

## Commands in the game directory

| Command | Effect |
| --- | --- |
| `./ioql` | Run the existing native Steam host and the game. The host exits with the session. |
| `./ioql --check` | Verify required local game files and run the host dependency check without signing in. |
| `./ioql --settings` | Edit the existing terminal settings, including game and backend CPU affinity, nice levels, and Vulkan or OpenGL. |
| `./ioql --version` | Print both component versions. |

The usual `--prepare` and `--compat-report` maintenance commands remain available. Settings stay in the IOQL Headless XDG config directory. Running a second session is blocked. In-game options are in **Settings → ++** and the regular Sound, HUD and Crosshair tabs. See the gameplay guide in `contrib/plusplus/GUIDE.md` in the source tree or `GUIDE.md` in the built package.

## Build from source

On Linux x86-64, use GCC and G++, GNU Make, patch, CMake, Ninja, pkg-config, Python 3, zip and the usual SDL3 and graphics development packages. Extract the complete source archive into a path without spaces. Run from the source root

```sh
JOBS=6 make ioql-test
```

Use `make ioql` for just the build. The result is `build/ioql-release/`. Copy it out before adding game data. The build refuses to overwrite a customized release directory. The client, SDL3 and launcher use `-O3 -march=native`. The separate host retains its upstream build options. Rebuild locally for another processor.

The ZIP includes all six game dependencies. Both the ZIP and patch include the required IOQL Headless 0.1.3 sources and licenses in `deps/ioql-headless`. The build verifies these files against `contrib/ioql/headless.sha256` and applies the frontend patch to a temporary copy. An optional `IOQL_HEADLESS_SRC` override accepts the same pinned sources. No separate launcher checkout is necessary.
