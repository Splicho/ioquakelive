#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run from the source root. With no arguments use project content and a
# small temporary optional pack. Alternatively pass the release PK3s and
# expected counts for sounds, crosshairs and fonts, in that order.
set -euo pipefail
out=$(mktemp -d "${TMPDIR:-/tmp}/ioql-pure.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT
gcc -std=gnu11 -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections \
    -Wl,--gc-sections '-DARCH_STRING="test"' -Itests -DUSE_LOCAL_HEADERS -DNO_GZIP \
    "$(dirname -- "$0")/plusplus_pure.c" code/qcommon/{q_shared,md4,unzip,ioapi}.c \
    code/zlib/{adler32,crc32,inffast,inflate,inftrees,zutil}.c -lm -o "$out/pp_pure"
if [[ $# == 0 ]]; then
    python3 - "$out" <<'PY'
from pathlib import Path
import sys, zipfile
out = Path(sys.argv[1])
root = Path("content/pak01")
media = ["sound/feedback/pp/pulse.wav", "gfx/pp/diamond.tga", "fonts/Barlow-Bold.ttf"]
with zipfile.ZipFile(out/"pak01.pk3", "w", zipfile.ZIP_DEFLATED) as pack:
    for pattern in ["sound/feedback/pp/*.wav", "gfx/pp/*.tga", "fonts/Barlow-*.ttf",
                    "fonts/LiberationSans-Regular.ttf", "sound/feedback/hit25QC.wav"]:
        for path in sorted(root.glob(pattern)):
            pack.write(path, path.relative_to(root))
with zipfile.ZipFile(out/"zz-pp-media.pk3", "w", zipfile.ZIP_DEFLATED) as pack:
    for path, dest in zip(media, ["pp/sounds/test.wav", "pp/cross/diamond.tga", "pp/fonts/test.ttf"]):
        pack.write(root/path, dest)
PY
    set -- "$out"/{pak01,zz-pp-media}.pk3 1 1 1
fi
"$out/pp_pure" "$@"
