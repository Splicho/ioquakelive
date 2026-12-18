#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run from any directory. No client build, game data, display or network needed.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
for tool in gcc cc python3; do
    command -v "$tool" >/dev/null || { echo "Missing tool $tool" >&2; exit 1; }
done
sdl=()
if [[ -r code/SDL3/include/SDL3/SDL_opengl.h ]]; then
    sdl=(-Icode/SDL3/include)
elif command -v pkg-config >/dev/null && pkg-config --exists sdl3; then
    read -r -a sdl <<<"$(pkg-config --cflags sdl3)"
else
    echo 'OpenGL 2 needs SDL3 headers. Extract the complete source ZIP, initialize code/SDL3 or install SDL3 development headers.' >&2
    exit 1
fi

out=$(mktemp -d "${TMPDIR:-/tmp}/ioql-pp.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT
flags=(-std=gnu11 -O2 -fno-strict-aliasing -ffp-contract=off -ffunction-sections
       -fdata-sections -Wl,--gc-sections "-DARCH_STRING=\"$(uname -m)\"")
# Link only the code exercised by each test. Keep assertions enabled.
run_test() {
    local name=$1
    shift
    printf '\nTesting %s\n' "$name"
    gcc "${flags[@]}" "$@" -lm -o "$out/$name"
    "$out/$name"
}

for test in timing wait stats ports hitgain; do
    run_test "pp_$test" "tests/pp_$test.c"
done
run_test pp_pause "${sdl[@]}" tests/pp_pause.c
run_test plusplus_fonts tests/plusplus_fonts.c code/renderercommon/tr_fontstash.c code/renderercommon/tr_stbtt.c
math=code/qcommon/q_math.c
run_test pp_hits -DMISSIONPACK tests/pp_hits.c "$math" code/qcommon/q_shared.c
run_test plusplus_menu -DUI tests/plusplus_menu.c "$math" code/qcommon/q_shared.c
run_test pp_visuals -DCGAME tests/pp_visuals.c "$math"
run_test pp_renderer_vk tests/pp_renderer.c "$math"
run_test pp_renderer_gl1 -DTEST_GL1 tests/pp_renderer.c "$math"
# The stock GL2 RB_AddQuadStampRef passes const vectors to a non-const API.
run_test pp_renderer_gl2 -DTEST_GL2 -Wno-discarded-qualifiers "${sdl[@]}" tests/pp_renderer.c "$math" code/renderergl2/tr_extramath.c

printf '\nTesting renderer sorting and rail geometry\n'
python3 tests/renderer_sort_regression.py
bash tests/plusplus_practice.sh
bash tests/pp_pure.sh
echo 'All fifteen ++ tests and three renderer regressions passed.'
