/*
===========================================================================
Copyright (C) 2026 ioquakelive contributors

This file is part of ioquakelive source code.

ioquakelive source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

ioquakelive source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with ioquakelive source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// Missile smoke modes (cg_smoke).
//
// 0 keeps the classic flat sprites.  1 and 2 hand every trail puff to the
// renderer as an RT_SMOKE event and let it light, soften and (in 2) simulate
// the smoke; see code/renderergl2/tr_smoke.c.  The renderer says what it can
// do through r_smokeCaps, so with another renderer, or without compute
// shaders for mode 2, the mode drops to what works.

#include "cg_local.h"

int CG_SmokeMode(void) {
    static int frame = -1;
    static int mode;
    int caps;

    if (frame == cg.clientFrame)
        return mode;
    frame = cg.clientFrame;

    mode = cg_smoke.integer;
    if (mode <= 0) {
        mode = 0;
        return mode;
    }

    caps = (int)trap_Cvar_VariableValue("r_smokeCaps");
    if (mode > caps)
        mode = caps;
    return mode;
}

void CG_SmokeTrailPuff(const vec3_t origin, const vec3_t velocity, int time, int life, float radius, int trail, smokeTrailType_t type) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SMOKE;
    VectorCopy(origin, re.origin);
    VectorCopy(velocity, re.oldorigin);
    re.radius = radius;
    re.frame = time;
    re.oldframe = life;
    re.skinNum = trail;
    re.hModel = type;
    trap_R_AddRefEntityToScene(&re);
}
