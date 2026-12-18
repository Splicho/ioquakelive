"""Test GL2 world-to-HUD batching without a game or graphics context."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
gl2 = root / 'code/renderergl2'


def function(file, signature):
    source = (gl2 / file).read_text(encoding='utf-8')
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


program = r'''
#define USE_RENDERER_DLOPEN
#include "tr_local.h"

refimport_t ri;
trGlobals_t tr;
backEndState_t backEnd;
glRefConfig_t glRefConfig;
shaderCommands_t tess;
static cvar_t off;
cvar_t *r_debugSort = &off, *r_showtris = &off, *r_shownormals = &off;
static float uploadedWidth;

void FBO_Bind(FBO_t *fbo) {}
void RB_SetGL2D(void) {}
void GLimp_LogComment(char *msg) {}
void RB_CheckOverflow(int v, int i) { abort(); }
void RB_ShadowTessEnd(void) { abort(); }
void VaoCache_Commit(void) { abort(); }
static void DrawTris(shaderCommands_t *input) { abort(); }
static void DrawNormals(shaderCommands_t *input) { abort(); }
void R_DrawElements(int count, int first) {}
void RB_UpdateTessVao(unsigned int attribs) {
    uploadedWidth = tess.xyz[1][0] - tess.xyz[0][0];
}
void RB_StageIteratorGeneric(void) {
    if (tess.useInternalVao) RB_UpdateTessVao(ATTR_POSITION);
}
'''
program += function('tr_shade.c', 'void RB_BeginSurface(')
program += function('tr_shade.c', 'void RB_EndSurface(')
program += function('tr_surface.c', 'void RB_InstantQuad2(')
program += function('tr_backend.c', 'const void* RB_StretchPic(')
program += r'''
int main(void) {
    shader_t bubble = {0};
    stretchPicCommand_t icon = {0};
    vec4_t screen[4] = {{0,1080}, {1920,1080}, {1920,0}, {0,0}};
    vec2_t uv[4] = {{0,1}, {1,1}, {1,0}, {0,0}};

    // The last world sprite and first teammate icon use the same chat frame.
    bubble.optimalStageIteratorFunc = RB_StageIteratorGeneric;
    RB_BeginSurface(&bubble, 3, 0);
    tess.numVertexes = 4;
    tess.numIndexes = 6;
    RB_EndSurface();
    RB_InstantQuad2(screen, uv);

    icon.shader = &bubble;
    icon.x = 960;
    icon.y = 540;
    icon.w = icon.h = 12;
    RB_StretchPic(&icon);
    icon.x += 50;
    RB_StretchPic(&icon);
    if (tess.numVertexes != 8 || tess.numIndexes != 12) return 1;
    RB_EndSurface();
    printf("HUD width requested %.0f, uploaded %.0f\n", icon.w, uploadedWidth);
    if (uploadedWidth != icon.w) return 2;
    if (backEnd.currentEntity != &backEnd.entity2D || tess.fogNum != 0) return 3;
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='gl2-hud-') as tmp:
    src = Path(tmp) / 'hud.c'
    exe = src.with_suffix('.exe' if os.name == 'nt' else '')
    src.write_text(program, encoding='utf-8')
    sdl = root / 'code/SDL3/include'
    if shutil.which('cl'):
        args = ['cl', '/nologo', f'/I{gl2}', f'/I{sdl}', str(src), f'/Fe:{exe}']
    else:
        args = ['cc', f'-I{gl2}', f'-I{sdl}', str(src), '-o', str(exe)]
        if os.name != 'nt':
            args.append('-DARCH_STRING="test"')
    subprocess.run(args, cwd=tmp, check=True)
    subprocess.run([str(exe)], cwd=tmp, check=True)
