// SPDX-License-Identifier: GPL-2.0-or-later
// Each renderer frees the input buffer on failure. A successful registration
// with freeData set transfers it to fontstash until the context is deleted.
#include "../code/renderercommon/tr_fontstash.h"
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *load(const char *name, int *size) {
    FILE *file = fopen(name, "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    *size = ftell(file);
    rewind(file);
    unsigned char *data = malloc(*size);
    assert(data && fread(data, 1, *size, file) == (size_t)*size);
    fclose(file);
    return data;
}

int main(int argc, char **argv) {
    FONSparams params = {0};
    int size;
    params.width = params.height = 128;
    FONScontext *ctx = fonsCreateInternal(&params);
    assert(ctx);
    for (int i = 0; i < 32; ++i) {
        unsigned char *invalid = calloc(1, 12);
        assert(invalid);
        assert(fonsAddFont(ctx, "unsupported", invalid, 12, 1) == FONS_INVALID);
        free(invalid);
        assert(fonsGetFontByName(ctx, "unsupported") == FONS_INVALID);
    }
    for (int i = 1; i < argc; ++i) {
        unsigned char *symbol = load(argv[i], &size);
        assert(fonsAddFont(ctx, "symbol", symbol, size, 1) == FONS_INVALID);
        free(symbol);
    }
    const char *name = "content/pak01/fonts/Barlow-Regular.ttf";
    unsigned char *data = load(name, &size);
    assert(fonsAddFont(ctx, "truncated", data, 11, 1) == FONS_INVALID);
    assert(fonsAddFont(ctx, "valid", data, size, 1) == 0);
    assert(fonsGetFontByName(ctx, "valid") == 0);
    fonsDeleteInternal(ctx);
    puts("PASS rejected HUD fonts keep caller ownership and the next valid font loads");
    return 0;
}
