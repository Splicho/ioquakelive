<p align="center">
  <img src="misc/quakezero-banner.gif" width="100%" alt="Quake Zero">
</p>

<h1 align="center">Quake Zero</h1>

<p align="center">
  An open-source Quake Live port, built on ioquake3.
</p>

<p align="center">
  <a href="https://github.com/foressssst/quakezero/releases/latest"><img src="https://img.shields.io/github/v/release/foressssst/quakezero?label=stable&color=4073FF" alt="Latest stable release"></a>
  <a href="https://github.com/foressssst/quakezero/releases"><img src="https://img.shields.io/github/v/release/foressssst/quakezero?include_prereleases&label=latest%20build&color=F5A623" alt="Latest release including previews"></a>
  <a href="https://github.com/foressssst/quakezero/releases"><img src="https://img.shields.io/github/downloads/foressssst/quakezero/total?label=downloads&color=4073FF" alt="Total downloads"></a>
  <a href="https://github.com/foressssst/quakezero/actions/workflows/build.yml"><img src="https://img.shields.io/github/actions/workflow/status/foressssst/quakezero/build.yml?branch=main&label=build" alt="Build status"></a>
  <a href="COPYING.txt"><img src="https://img.shields.io/badge/license-GPL--2.0-4073FF" alt="GPL v2 license"></a>
  <a href="https://discord.gg/JKDWykm2Jy"><img src="https://img.shields.io/badge/Discord-Quake%20Club-5865F2?logo=discord&logoColor=white" alt="Quake Club Discord"></a>
</p>

<p align="center">
  <a href="https://github.com/foressssst/quakezero/releases/latest"><b>Download</b></a> ·
  <a href="https://github.com/foressssst/quakezero/releases">Releases</a> ·
  <a href="https://quakeclub.com/quakezero">Website</a> ·
  <a href="https://discord.gg/JKDWykm2Jy">Discord</a> ·
  <a href="#espanol">Español</a>
</p>

Quake Zero (QZ) is an independent, open-source port of Quake Live maintained by [Quake Club](https://quakeclub.com). It is based on the [ioquake3](https://ioquake3.org/) engine and targets compatibility with the retail Steam version of Quake Live (build 1069).

The goal is to keep the game we know while improving performance, input, rendering and support for modern hardware. You can play on existing Quake Live servers without asking other players to switch clients.

The project began as a fork of [Thomas Jones' ioquakelive](https://github.com/tjone270/ioquakelive). It was renamed to Quake Zero to distinguish the two projects. The name is a reference to [the original announcement of Quake Live at QuakeCon 2007](https://www.gamespot.com/articles/e3-2008-carmack-ids-quake-live/1100-6193726/). ioquake3 remains the foundation of the engine and accounts for most of its code.

## Download and play

**You need to own [Quake Live on Steam](https://store.steampowered.com/app/282440/Quake_Live/).** Quake Zero is free, but it does not include the original Quake Live game data. It requires `pak00.pk3` from your own installation.

Choose a [stable release](https://github.com/foressssst/quakezero/releases/latest) for regular play, or visit [all releases](https://github.com/foressssst/quakezero/releases) to try a preview. Previews are experimental and may contain regressions.

The following are the installer filenames under the new Quake Zero name. Older releases may use the previous project name; select the matching asset from the release you want to install.

| Platform | Installer |
| --- | --- |
| Windows x64 | [`quakezero-setup-windows-x64.exe`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-windows-x64.exe) |
| Windows ARM64 | [`quakezero-setup-windows-arm64.exe`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-windows-arm64.exe) |
| Linux x86_64 | [`quakezero-setup-linux-x86_64.tar.gz`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-linux-x86_64.tar.gz) |
| Linux ARM64 | [`quakezero-setup-linux-arm64.tar.gz`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-linux-arm64.tar.gz) |
| macOS (Apple Silicon) | [`quakezero-setup-macos.zip`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-macos.zip) |
| macOS (Intel) | [`quakezero-setup-macos-x86_64.zip`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-macos-x86_64.zip) |

1. Download the package for your platform. Extract the archive if necessary, then open the installer.
2. Choose where to install Quake Zero. The launcher looks for your Quake Live installation and offers to import your configs, HUDs and demos.
3. Start the game from the launcher to keep it up to date.

If your installation is not detected, select your own `pak00.pk3` manually. Your Steam installation is left intact.

On Windows and Linux, the launcher uses Vulkan on supported systems and falls back to OpenGL otherwise. On macOS, OpenGL is the default. To try preview releases, enable **Experimental versions** in the launcher menu.

Already using ioquakelive or ioquakezero? The new launcher migrates existing installations to the new name, preserving your player files and settings.

## Features

| | |
| --- | --- |
| **Compatibility** | Quake Live retail servers, existing configs and familiar gameplay. |
| **Rendering** | OpenGL, OpenGL 2 and Vulkan; NVIDIA Reflex and AMD Anti-Lag 2 on supported Vulkan configurations. |
| **Performance and input** | Unlocked FPS, high-polling-rate mouse support and multithreaded asset loading. |
| **Customization** | In-game HUD editor, crosshair settings and additional visual and audio options. |
| **Demos and streaming** | Improved demo playback, video export, instant replay and local Streamer Mode data for custom overlays. |
| **Launcher** | Installation, automatic updates, server browser, and integration with Quake Club. |

See the [release notes](https://github.com/foressssst/quakezero/releases) for version-specific changes. Our aim is to preserve retail gameplay; changes that affect competitive play are particularly important to test and discuss.

## Official builds and security

Official game builds are produced from this repository using [GitHub Actions](https://github.com/foressssst/quakezero/actions). The source, build workflows and release history are public.

- Installers with a GitHub artifact attestation can be checked using the [GitHub CLI](https://cli.github.com/):

  ```bash
  gh attestation verify quakezero-setup-windows-x64.exe -R foressssst/quakezero
  ```

  Replace the filename with the installer you downloaded. An attestation verifies build provenance, not whether the program is free of vulnerabilities.
- The launcher checks downloaded files against their SHA-256 hashes. Starting with the 4.0.0 preview series, it also verifies the Ed25519 signature of the version manifest before installing, updating or repairing a release.
- The game code is public. The launcher is maintained in a separate private repository and is distributed with official releases.
- The game and launcher contact GitHub and Cloudflare for releases and updates, and [Quake Club](https://quakeclub.com) for integrated services such as servers, matches, profiles, demos and news.

Download only from the project's release page. If your browser, SmartScreen or antivirus flags a file, check its provenance and the details of the warning before running it. Do not assume a warning is a false positive simply because the game is open source. Update-manifest signatures and Windows executable code signing are separate protections.

## Building from source

<details>
<summary>Build instructions for Windows, Linux and macOS</summary>

The repository uses Git submodules for SDL3, curl, libogg, libvorbis, opus, opusfile, and FFmpeg. To clone the repository along with its dependencies, run:

```bash
git clone --recursive https://github.com/foressssst/quakezero.git
cd quakezero
```

If you have already cloned the repository, you can download or update the submodules with:

```bash
git submodule update --init --recursive
```

To run the game once it's built you need the `pak00.pk3` file from your Quake Live installation. If the game doesn't find it in Steam automatically, copy it to the `baseqz` folder next to the executable.

### Windows

You need Visual Studio 2026 or its Build Tools, with the "Desktop development with C++" workload.

Installing [NASM](https://www.nasm.us/) is optional. If it's installed in its default folder, JPEG image loading is optimized.

Training Center videos are played using FFmpeg. To build it, you need MSYS2 with the `make` and `diffutils` packages installed. Before building the game, run `powershell -ExecutionPolicy Bypass -File code\tools\Build-FFmpeg.ps1` (add `-Platform ARM64` when building for ARM64).

This step is optional. If skipped, the game will still build and run normally, but Training Center videos will not be available.

From the Visual Studio Developer PowerShell, run:

```powershell
msbuild misc\msvc\quakezero.sln /p:Configuration=Release /p:Platform=x64 /m
```

The binaries are placed in `build\Release\x64\`.

To build for ARM64 you also need the MSVC ARM64 component, available from the Visual Studio installer. In this case, build SDL3 first and then the game solution:

```powershell
powershell -ExecutionPolicy Bypass -File code\tools\Build-SDL3.ps1
msbuild misc\msvc\quakezero.sln /p:Configuration=Release /p:Platform=ARM64 /m
```

The binaries are placed in `build\Release\arm64\`.

### Linux

Install the dependencies we use in our Ubuntu 22.04 build environment:

```bash
sudo apt-get install -y build-essential git zip pkg-config cmake ninja-build nasm \
  libfreetype-dev libogg-dev libvorbis-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev \
  libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev libdrm-dev libgbm-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libibus-1.0-dev
```

Before building the game, build FFmpeg to enable Training Center video playback:

```bash
sh code/tools/build-ffmpeg.sh code/libs/ffmpeg/linux-x86_64 --enable-pic
```

When building for ARM64, replace `linux-x86_64` with `linux-arm64`.

Build SDL3 from its submodule first, then the game:

```bash
cmake -S code/SDL3 -B build/SDL3 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" -DCMAKE_INSTALL_LIBDIR=lib \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3
cmake --install build/SDL3

PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig" make release -j"$(nproc)"
cp -L sdl3-local/lib/libSDL3.so.0 build/release-linux-x86_64/
```

The binaries are placed in `build/release-linux-x86_64/`.

On ARM64, the output folder is `build/release-linux-arm64/`. Remember to use that same path in the `cp` command.

### macOS

You need the Xcode command line tools and [Homebrew](https://brew.sh/).

Before building the game, build FFmpeg to enable Training Center video playback:

```bash
sh code/tools/build-ffmpeg.sh code/libs/ffmpeg/darwin-arm64 --extra-cflags=-mmacosx-version-min=11.0 --extra-ldflags=-mmacosx-version-min=11.0
```

For Apple Silicon computers:

```bash
brew install cmake pkgconf freetype libogg libvorbis

cmake -S code/SDL3 -B build/SDL3 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3 -j"$(sysctl -n hw.logicalcpu)"
cmake --install build/SDL3

PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig" make release USE_LOCAL_HEADERS=0 ARCH=arm64 -j"$(sysctl -n hw.logicalcpu)"
```

For Macs with an Intel processor, replace `arm64` with `x86_64` in every command and add `MACOSX_VERSION_MIN=11.0` to the `make` command.

The binaries are placed in `build/release-darwin-arm64/` or `build/release-darwin-x86_64/`, depending on the architecture.

The build workflows also cover `.app` packaging, including MoltenVK.

Platform-specific build and packaging commands are available in [`build.yml`](.github/workflows/build.yml) and [`macos-intel.yml`](.github/workflows/macos-intel.yml).

The launcher is developed in a separate private repository and distributed with official Quake Zero releases. The game's source code remains public.

### Repository layout

| Folder | Contents |
| --- | --- |
| `code/client`, `code/server`, `code/qcommon` | Engine code |
| `code/cgame`, `code/game`, `code/ui` | Game modules |
| `code/renderergl1`, `code/renderergl2`, `code/renderervk` | OpenGL, OpenGL 2 and Vulkan renderers |
| `content/pak01` | Quake Zero's own files, packed into `pak01.pk3` |
| `misc/msvc` | Visual Studio solution |
| `.github/workflows` | Build and release workflows |

</details>

## Support and contributing

If you find a bug, please open an [issue](https://github.com/foressssst/quakezero/issues) or visit the support channel on the [Quake Club Discord](https://discord.gg/JKDWykm2Jy). Include the game version, operating system, renderer, steps to reproduce and, if relevant, your config or logs. If the behavior differs from retail, that comparison is especially helpful.

Pull requests, bug reports, testing and translations are welcome. Read the [contributing guidelines](.github/CONTRIBUTING.md) before submitting changes. You do not need to be a developer to help improve the game.

## Credits and license

Quake Zero is built on years of work by the Quake community, including:

- [ioquake3](https://github.com/ioquake/ioq3) — the engine at the core of the project.
- [ioquakelive](https://github.com/tjone270/ioquakelive) by Thomas Jones — the starting point for this project.
- [Quake3e](https://github.com/ec-/Quake3e) and [CPMA](https://playmorepromode.com/) — projects whose work has contributed to Quake Zero.

Quake Zero's source code is distributed under the [GNU General Public License v2](COPYING.txt). Third-party components retain their respective licenses. The license does not cover the proprietary Quake Live game data, which remains the property of its respective rights holders.

Quake Zero is an independent community project, not an official release of id Software or Bethesda.

<a id="espanol"></a>

## Español

<details>
<summary><b>Leer el README en español</b></summary>

Quake Zero (QZ) es un port independiente y de código abierto de Quake Live, mantenido por [Quake Club](https://quakeclub.com). Está desarrollado sobre el motor de [ioquake3](https://ioquake3.org/) y busca mantener la compatibilidad con la versión retail de Quake Live en Steam (build 1069).

La idea es conservar el juego que conocemos y mejorar su rendimiento, input, gráficos y compatibilidad con hardware moderno. Puedes jugar en los servidores de Quake Live de siempre sin que los demás jugadores tengan que cambiar de cliente.

El proyecto nació como un fork del [ioquakelive de Thomas Jones](https://github.com/tjone270/ioquakelive). Adoptamos el nombre Quake Zero para distinguir ambos proyectos. El nombre hace referencia al [anuncio original de Quake Live en QuakeCon 2007](https://www.gamespot.com/articles/e3-2008-carmack-ids-quake-live/1100-6193726/). ioquake3 sigue siendo la base del motor y de la mayor parte de su código.

## Descargar y jugar

**Necesitas tener [Quake Live en Steam](https://store.steampowered.com/app/282440/Quake_Live/).** Quake Zero es gratuito, pero no incluye los archivos originales del juego. Necesita el `pak00.pk3` de tu propia instalación.

Recomendamos la [última versión estable](https://github.com/foressssst/quakezero/releases/latest) para jugar normalmente. Si quieres probar novedades antes de que lleguen a la estable, puedes descargar las previews desde [Releases](https://github.com/foressssst/quakezero/releases). Son versiones experimentales y pueden tener errores.

Estos son los nombres de los instaladores a partir del cambio a Quake Zero. Las versiones anteriores pueden conservar el nombre antiguo; descarga el archivo correspondiente a tu sistema desde la release que quieras instalar.

| Sistema | Instalador |
| --- | --- |
| Windows x64 | [`quakezero-setup-windows-x64.exe`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-windows-x64.exe) |
| Windows ARM64 | [`quakezero-setup-windows-arm64.exe`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-windows-arm64.exe) |
| Linux x86_64 | [`quakezero-setup-linux-x86_64.tar.gz`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-linux-x86_64.tar.gz) |
| Linux ARM64 | [`quakezero-setup-linux-arm64.tar.gz`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-linux-arm64.tar.gz) |
| macOS (Apple Silicon) | [`quakezero-setup-macos.zip`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-macos.zip) |
| macOS (Intel) | [`quakezero-setup-macos-x86_64.zip`](https://github.com/foressssst/quakezero/releases/download/v4.0.0-preview-1/quakezero-setup-macos-x86_64.zip) |

1. Descarga el paquete para tu sistema, descomprímelo si corresponde y abre el instalador.
2. Elige dónde instalar Quake Zero. El launcher buscará tu instalación de Quake Live y te ofrecerá importar tus configs, HUDs y demos.
3. Inicia el juego desde el launcher para mantenerlo actualizado.

Si no encuentra tu instalación, puedes seleccionar manualmente tu `pak00.pk3`. La instalación de Steam no se modifica.

En Windows y Linux, el launcher utiliza Vulkan en equipos compatibles y OpenGL en los demás. En macOS, OpenGL es la opción predeterminada. Para probar las previews, activa **Experimental versions** en el menú del launcher.

Si ya utilizas ioquakelive o ioquakezero, el nuevo launcher migra tu instalación al nuevo nombre, conservando tus archivos y ajustes.

## Características

| | |
| --- | --- |
| **Compatibilidad** | Servidores retail de Quake Live, configs existentes y la jugabilidad de siempre. |
| **Gráficos** | OpenGL, OpenGL 2 y Vulkan; NVIDIA Reflex y AMD Anti-Lag 2 en configuraciones Vulkan compatibles. |
| **Rendimiento e input** | FPS desbloqueados, soporte para mouse con altas tasas de polling y carga de recursos en varios hilos. |
| **Personalización** | Editor de HUD dentro del juego, ajustes de mira y más opciones gráficas y de sonido. |
| **Demos y streaming** | Mejoras en la reproducción de demos, exportación de video, replay instantáneo y datos locales del modo streamer para overlays personalizados. |
| **Launcher** | Instalación, actualizaciones automáticas, navegador de servidores e integración con Quake Club. |

Consulta las [notas de cada versión](https://github.com/foressssst/quakezero/releases) para conocer los cambios. Buscamos conservar la jugabilidad de retail; los cambios que pueden afectar al juego competitivo son especialmente importantes de probar y discutir.

## Compilaciones oficiales y seguridad

Las compilaciones oficiales del juego se generan desde este repositorio mediante [GitHub Actions](https://github.com/foressssst/quakezero/actions). El código fuente, los workflows y el historial de releases son públicos.

- Los instaladores con attestations de GitHub se pueden verificar con [GitHub CLI](https://cli.github.com/):

  ```bash
  gh attestation verify quakezero-setup-windows-x64.exe -R foressssst/quakezero
  ```

  Reemplaza el nombre del archivo por el del instalador que descargaste. La attestation permite comprobar la procedencia de la compilación, no garantiza que el programa esté libre de vulnerabilidades.
- El launcher comprueba los archivos descargados mediante sus hashes SHA-256. A partir de las previews de la 4.0.0, también verifica la firma Ed25519 del manifiesto de cada versión antes de instalarla, actualizarla o repararla.
- El código del juego es público. El launcher se mantiene en un repositorio privado independiente y se distribuye junto con las versiones oficiales.
- El juego y el launcher se conectan a GitHub y Cloudflare para consultar y descargar actualizaciones, y a [Quake Club](https://quakeclub.com) para mostrar servicios integrados como servidores, partidas, perfiles, demos y noticias.

Descarga el juego únicamente desde las releases del proyecto. Si el navegador, SmartScreen o tu antivirus detectan un archivo como sospechoso, revisa su procedencia y los detalles de la advertencia antes de ejecutarlo. Que el código sea público no significa que cualquier alerta sea un falso positivo. La firma de las actualizaciones y la firma de los ejecutables de Windows son medidas distintas.

## Compilar desde el código fuente

<details>
<summary>Instrucciones para Windows, Linux y macOS</summary>

El repositorio utiliza submódulos de Git para SDL3, curl, libogg, libvorbis, opus, opusfile y FFmpeg. Para clonar el repositorio junto con sus dependencias, ejecuta:

```bash
git clone --recursive https://github.com/foressssst/quakezero.git
cd quakezero
```

Si ya tienes el repositorio clonado, puedes descargar o actualizar los submódulos con:

```bash
git submodule update --init --recursive
```

Para ejecutar el juego una vez compilado necesitarás el archivo `pak00.pk3` de tu instalación de Quake Live. Si el juego no lo encuentra automáticamente en Steam, cópialo a la carpeta `baseqz` junto al ejecutable.

### Windows

Necesitas Visual Studio 2026 o sus Build Tools, con la carga de trabajo «Desarrollo para el escritorio con C++».

La instalación de [NASM](https://www.nasm.us/) es opcional. Si se encuentra instalado en su carpeta por defecto, se optimizará la carga de imágenes JPEG.

Los videos del Training Center se reproducen mediante FFmpeg. Para compilarlo necesitas MSYS2 con los paquetes `make` y `diffutils` instalados. Antes de compilar el juego, ejecuta `powershell -ExecutionPolicy Bypass -File code\tools\Build-FFmpeg.ps1` (agrega `-Platform ARM64` si estás compilando para ARM64).

Este paso es opcional. Si decides omitirlo, podrás compilar y ejecutar el juego con normalidad, pero los videos del Training Center no estarán disponibles.

Desde la Developer PowerShell de Visual Studio, ejecuta:

```powershell
msbuild misc\msvc\quakezero.sln /p:Configuration=Release /p:Platform=x64 /m
```

Los binarios se generan en `build\Release\x64\`.

Para compilar en ARM64 también necesitas el componente de MSVC para ARM64, disponible desde el instalador de Visual Studio. En este caso, primero debes compilar SDL3 y luego la solución del juego:

```powershell
powershell -ExecutionPolicy Bypass -File code\tools\Build-SDL3.ps1
msbuild misc\msvc\quakezero.sln /p:Configuration=Release /p:Platform=ARM64 /m
```

Los binarios se generan en `build\Release\arm64\`.

### Linux

Instala las dependencias que utilizamos en nuestro entorno de compilación de Ubuntu 22.04:

```bash
sudo apt-get install -y build-essential git zip pkg-config cmake ninja-build nasm \
  libfreetype-dev libogg-dev libvorbis-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev \
  libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev libdrm-dev libgbm-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libibus-1.0-dev
```

Antes de compilar el juego, compila FFmpeg para habilitar la reproducción de los videos del Training Center:

```bash
sh code/tools/build-ffmpeg.sh code/libs/ffmpeg/linux-x86_64 --enable-pic
```

Si estás compilando para ARM64, reemplaza `linux-x86_64` por `linux-arm64`.

Primero compila SDL3 desde su submódulo y luego el juego:

```bash
cmake -S code/SDL3 -B build/SDL3 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" -DCMAKE_INSTALL_LIBDIR=lib \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3
cmake --install build/SDL3

PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig" make release -j"$(nproc)"
cp -L sdl3-local/lib/libSDL3.so.0 build/release-linux-x86_64/
```

Los binarios se generan en `build/release-linux-x86_64/`.

En ARM64, la carpeta de salida es `build/release-linux-arm64/`. Recuerda utilizar esta misma ruta en el comando `cp`.

### macOS

Necesitas las herramientas de línea de comandos de Xcode y [Homebrew](https://brew.sh/).

Antes de compilar el juego, compila FFmpeg para habilitar la reproducción de los videos del Training Center:

```bash
sh code/tools/build-ffmpeg.sh code/libs/ffmpeg/darwin-arm64 --extra-cflags=-mmacosx-version-min=11.0 --extra-ldflags=-mmacosx-version-min=11.0
```

Para equipos con Apple Silicon:

```bash
brew install cmake pkgconf freetype libogg libvorbis

cmake -S code/SDL3 -B build/SDL3 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
  -DCMAKE_INSTALL_PREFIX="$PWD/sdl3-local" \
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF
cmake --build build/SDL3 -j"$(sysctl -n hw.logicalcpu)"
cmake --install build/SDL3

PKG_CONFIG_PATH="$PWD/sdl3-local/lib/pkgconfig" make release USE_LOCAL_HEADERS=0 ARCH=arm64 -j"$(sysctl -n hw.logicalcpu)"
```

Para equipos Mac con procesador Intel, reemplaza `arm64` por `x86_64` en todos los comandos y agrega `MACOSX_VERSION_MIN=11.0` al comando `make`.

Los binarios se generan en `build/release-darwin-arm64/` o `build/release-darwin-x86_64/`, dependiendo de la arquitectura.

El empaquetado de la aplicación `.app`, incluido MoltenVK, se describe en los workflows de compilación.

Los comandos de compilación y empaquetado de cada plataforma están en [`build.yml`](.github/workflows/build.yml) y [`macos-intel.yml`](.github/workflows/macos-intel.yml).

El launcher se desarrolla en un repositorio privado independiente y se distribuye junto con las versiones oficiales de Quake Zero. El código fuente del juego sigue siendo público.

### Estructura del repositorio

| Carpeta | Contenido |
| --- | --- |
| `code/client`, `code/server`, `code/qcommon` | Código del motor |
| `code/cgame`, `code/game`, `code/ui` | Módulos del juego |
| `code/renderergl1`, `code/renderergl2`, `code/renderervk` | Renderers OpenGL, OpenGL 2 y Vulkan |
| `content/pak01` | Archivos propios de Quake Zero incluidos en `pak01.pk3` |
| `misc/msvc` | Solución de Visual Studio |
| `.github/workflows` | Procesos de compilación y publicación de nuevas versiones |

</details>

## Soporte y contribuciones

Si encuentras un error, puedes abrir un [issue](https://github.com/foressssst/quakezero/issues) o escribir en el canal de soporte del [Discord de Quake Club](https://discord.gg/JKDWykm2Jy). Incluye la versión del juego, el sistema operativo, el renderer, los pasos para reproducir el problema y, si corresponde, tu config o logs. Si el comportamiento es distinto al de retail, esa comparación nos ayuda bastante.

Los pull requests, reportes de errores, pruebas y traducciones son bienvenidos. Consulta la [guía de contribución](.github/CONTRIBUTING.md) antes de enviar cambios. No necesitas ser desarrollador para ayudar a mejorar el juego.

## Créditos y licencia

Quake Zero se basa en años de trabajo de la comunidad de Quake:

- [ioquake3](https://github.com/ioquake/ioq3), el motor que constituye la base del proyecto.
- [ioquakelive](https://github.com/tjone270/ioquakelive), de Thomas Jones, punto de partida de este desarrollo.
- [Quake3e](https://github.com/ec-/Quake3e) y [CPMA](https://playmorepromode.com/), proyectos cuyo trabajo ha contribuido a Quake Zero.

El código fuente de Quake Zero se distribuye bajo la [licencia GNU GPL v2](COPYING.txt). Los componentes de terceros conservan sus respectivas licencias. Esta licencia no abarca los archivos propietarios de Quake Live, que pertenecen a sus respectivos titulares.

Quake Zero es un proyecto independiente de la comunidad, no una versión oficial de id Software ni Bethesda.

</details>

## Contributors / Colaboradores

Thanks to everyone who has contributed code, tested builds, reported bugs or helped keep the project going. / Gracias a todos los que han aportado código, probado versiones, reportado errores o ayudado al proyecto.

<table>
  <tr>
    <td align="center"><a href="https://github.com/scryd1ke"><img src="https://github.com/scryd1ke.png?size=128" width="56" alt="scryd1ke"><br><sub><b>scryd1ke</b></sub></a></td>
    <td align="center"><a href="https://github.com/Splicho"><img src="https://github.com/Splicho.png?size=128" width="56" alt="Splicho"><br><sub><b>Splicho</b></sub></a></td>
    <td align="center"><a href="https://github.com/mmranni"><img src="https://github.com/mmranni.png?size=128" width="56" alt="mmranni"><br><sub><b>mmranni</b></sub></a></td>
    <td align="center"><a href="https://github.com/bvillarroelr"><img src="https://github.com/bvillarroelr.png?size=128" width="56" alt="bvillarroelr"><br><sub><b>bvillarroelr</b></sub></a></td>
    <td align="center"><a href="https://github.com/pabtorreso"><img src="https://github.com/pabtorreso.png?size=128" width="56" alt="pabtorreso"><br><sub><b>pabtorreso</b></sub></a></td>
    <td align="center"><a href="https://github.com/firebotQL"><img src="https://github.com/firebotQL.png?size=128" width="56" alt="firebotQL"><br><sub><b>firebotQL</b></sub></a></td>
  </tr>
  <tr>
    <td align="center"><a href="https://github.com/d1zulya"><img src="https://github.com/d1zulya.png?size=128" width="56" alt="d1zulya"><br><sub><b>d1zulya</b></sub></a></td>
    <td align="center"><a href="https://github.com/mstshambler"><img src="https://github.com/mstshambler.png?size=128" width="56" alt="mstshambler"><br><sub><b>mstshambler</b></sub></a></td>
    <td align="center"><a href="https://github.com/maddvillain03"><img src="https://github.com/maddvillain03.png?size=128" width="56" alt="maddvillain03"><br><sub><b>maddvillain03</b></sub></a></td>
    <td align="center"><a href="https://github.com/sesencheg"><img src="https://github.com/sesencheg.png?size=128" width="56" alt="sesencheg"><br><sub><b>sesencheg</b></sub></a></td>
    <td align="center"><a href="https://github.com/p4oeNix"><img src="https://github.com/p4oeNix.png?size=128" width="56" alt="p4oeNix"><br><sub><b>p4oeNix</b></sub></a></td>
    <td align="center"><a href="https://github.com/diwoq"><img src="https://github.com/diwoq.png?size=128" width="56" alt="diwoq"><br><sub><b>diwoq</b></sub></a></td>
  </tr>
</table>

[All contributors / Todos los colaboradores](https://github.com/foressssst/quakezero/graphs/contributors)

---

The inherited ioquake3 README is preserved below for attribution and historical reference. Its build instructions and feature list refer to ioquake3, not Quake Zero.

Se conserva a continuación el README heredado de ioquake3 por atribución y referencia histórica. Sus instrucciones y características corresponden a ioquake3, no a Quake Zero.

<details>
<summary>README original de ioquake3 / Original ioquake3 README</summary>

![Build](https://github.com/ioquake/ioq3/workflows/Build/badge.svg)

                   ,---------------------------------------.
                   |   _                     _       ____  |
                   |  (_)___  __ _ _  _ __ _| |_____|__ /  |
                   |  | / _ \/ _` | || / _` | / / -_)|_ \  |
                   |  |_\___/\__, |\_,_\__,_|_\_\___|___/  |
                   |            |_|                        |
                   |                                       |
                   `--------- https://ioquake3.org --------'

The intent of this project is to provide a baseline Quake 3 which may be used
for further development and baseq3 fun.
Some of the major features currently implemented are:

  * SDL 2 backend
  * OpenAL sound API support (multiple speaker support and better sound
    quality)
  * Full x86_64 support on Linux
  * VoIP support, both in-game and external support through Mumble.
  * MinGW compilation support on Windows and cross compilation support on Linux
  * AVI video capture of demos
  * Much improved console autocompletion
  * Persistent console history
  * Colorized terminal output
  * Optional Ogg Vorbis support
  * Much improved QVM tools
  * Support for various esoteric operating systems
  * cl_guid support
  * HTTP/FTP download redirection (using cURL)
  * Multiuser support on Windows systems (user specific game data
    is stored in "%APPDATA%\Quake3")
  * PNG support
  * Web support via Emscripten
  * Many, many bug fixes

The map editor and associated compiling tools are not included. We suggest you
use a modern copy from http://icculus.org/gtkradiant/.

The original id software readme that accompanied the Q3 source release has been
renamed to id-readme.txt so as to prevent confusion. Please refer to the
website for updated status.

More documentation including a Player's Guide and Sysadmin Guide are on:
https://ioquake3.org/help/

If you've got issues that you aren't sure are worth filing as bugs, or just
want to chat, please visit our forums:
https://discourse.ioquake.org

# Credits

Maintainers

  * James Canete <use.less01@gmail.com>
  * Ludwig Nussel <ludwig.nussel@suse.de>
  * Thilo Schulz <arny@ats.s.bawue.de>
  * Tim Angus <tim@ngus.net>
  * Tony J. White <tjw@tjw.org>
  * Jack Slater <jack@ioquake.org>
  * Zack Middleton <zturtleman@gmail.com>

Significant contributions from

  * Ryan C. Gordon <icculus@icculus.org>
  * Andreas Kohn <andreas@syndrom23.de>
  * Joerg Dietrich <Dietrich_Joerg@t-online.de>
  * Stuart Dalton <badcdev@gmail.com>
  * Vincent S. Cojot <vincent at cojot dot name>
  * optical <alex@rigbo.se>
  * Aaron Gyes <floam@aaron.gy>

</details>
