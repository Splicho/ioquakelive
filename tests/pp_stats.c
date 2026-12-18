// SPDX-License-Identifier: GPL-2.0-or-later
#include "../code/qcommon/pp_stats.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    static ppHistory_t h;
    int i, j;
    assert(PP_Low(&h, 1) == 0);
    for (i = 0; i < 20; ++i) {
        for (j = 0; j < 500; ++j)
            PP_AddSample(&h, i == 0 && j < 10 ? 2000 : 1000);
        PP_RollWindow(&h);
    }
    assert(h.frames == 10000);
    assert(PP_Low(&h, 1) == 500);
    assert(PP_Low(&h, 10) == 909);
    for (j = 0; j < 500; ++j) PP_AddSample(&h, 1000);
    PP_RollWindow(&h);
    assert(PP_Low(&h, 1) == 1000 && PP_Low(&h, 10) == 1000);
    memset(&h, 0, sizeof(h));
    PP_AddSample(&h, 1000000);
    PP_RollWindow(&h);
    assert(PP_Low(&h, 1) == 1);
    puts("Rolling 1% / 0.1% lows, expiry and long frames passed");
    return 0;
}
