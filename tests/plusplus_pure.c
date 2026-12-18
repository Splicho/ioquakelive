// SPDX-License-Identifier: GPL-2.0-or-later
// Run via tests/pp_pure.sh. Exercise the actual PK3 search path and client
// media catalog. Model the parsed sv_paks checksums without a game or network.
#include "../code/qcommon/files.c"
#define trap_FS_GetFileList FS_GetFileList
#define trap_FS_FOpenFile FS_FOpenFileByMode
#define trap_FS_FCloseFile FS_FCloseFile
#include "../code/game/bg_ppmedia.h"
#include "../code/game/bg_hitlibrary.h"
#include <assert.h>

// Simulate a renderer that would happily reuse any old cached handle.
// The cgame must check file availability before requesting one.
static vmCvar_t pp_font, pp_cross;
static int trap_R_Font_Register(const char *path) {
    assert(BG_PPFileSize(path) > 0);
    return !strncmp(path, "pp/", 3) ? 5 : 4;
}
static qhandle_t trap_R_RegisterShaderNoMip(const char *path) {
    assert(BG_PPFileSize(path) > 0);
    return !strncmp(path, "pp/", 3) ? 3 : 2;
}
#include "../code/cgame/pp_hud.h"

// Platform services needed for an archive-only search path.
static cvar_t debug;
cvar_t *com_protocol;
int demo_protocols[] = {0};
void *Z_MallocDebug(int size, char *label, char *file, int line) {
    void *ptr = calloc(1, size);
    assert(ptr);
    return ptr;
}
void Z_Free(void *ptr) { free(ptr); }
void QDECL Com_Printf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}
void QDECL Com_Error(int level, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    abort();
}
int Com_FilterPath(char *filter, char *name, int sensitive) { abort(); }
char **Sys_ListFiles(const char *dir, const char *ext, char *filter, int *count, qboolean subs) { abort(); }
void Sys_FreeFileList(char **list) { abort(); }
qboolean Sys_Mkdir(const char *path) { abort(); }
FILE *Sys_FOpen(const char *path, const char *mode) { abort(); }

static pack_t *mountPak(const char *path) {
    const char *slash = strrchr(path, '/');
    pack_t *pack = FS_LoadZipFile(path, slash ? slash + 1 : path);
    assert(pack && pack->numfiles > 0);
    return pack;
}

static void checkRead(const char *path, int available) {
    fileHandle_t file;
    unsigned char header[18];
    long len = FS_FOpenFileRead(path, &file, qfalse);
    assert(BG_PPFileSize(path) == len);
    assert((FS_FileIsInPAK(path, NULL) == 1) == available);
    if (!available) {
        assert(len < 0 && !file);
        return;
    }
    if (!file) fprintf(stderr, "Missing %s\n", path);
    assert(file && len >= (long)sizeof(header));
    assert(FS_Read(header, sizeof(header), file) == sizeof(header));
    FS_FCloseFile(file);
    if (!Q_stricmp(COM_GetExtension(path), "wav"))
        assert(!memcmp(header, "RIFF", 4) && !memcmp(header + 8, "WAVE", 4));
    if (!Q_stricmp(COM_GetExtension(path), "tga"))
        assert((header[12] || header[13]) && (header[14] || header[15]));
}

static int countMedia(const char *dir, const char *ext) {
    static char names[4096 * MAX_QPATH + 2];
    return FS_GetFileList(dir, ext, names, sizeof(names));
}

static void checkMedia(const char *label, int sounds, int crosses, int fonts) {
    static bgHitLibrary_t hits;
    BG_LoadHitLibrary(&hits);
    int nCross = countMedia("pp/cross", ".tga");
    int nFont = countMedia("pp/fonts", ".ttf");
    printf("%s optional media: %d sounds, %d crosshairs, %d fonts\n", label, hits.count, nCross, nFont);
    assert(hits.count == sounds && nCross == crosses && nFont == fonts);
    checkRead(BG_HitBeepFile(2, 0), 1);
    for (int i = 0; i < ARRAY_LEN(bgPPTones); ++i) checkRead(bgPPTones[i].path, 1);
    for (int i = 0; i < ARRAY_LEN(bgPPReticles); ++i) checkRead(bgPPReticles[i].path, 1);
    for (int i = 0; i < ARRAY_LEN(bgPPFonts); ++i) checkRead(bgPPFonts[i].path, 1);
}

int main(int argc, char **argv) {
    static const struct {
        const char *label;
        int numPaks, allowExtra;
    } states[] = {
        {"Offline", 0, 1}, {"Pure", 1, 0}, {"Approved", 2, 1},
        {"Pure again", 1, 0}, {"Disconnected", 0, 1}
    };
    assert(argc == 6); // pak01.pk3 optional.pk3 nSounds nCrosshairs nFonts
    searchpath_t builtin = { .pack = mountPak(argv[1]) };
    searchpath_t extra = { .pack = mountPak(argv[2]), .next = &builtin };
    assert(FS_IsEnginePak(builtin.pack) && !FS_IsEnginePak(extra.pack));
    const char *font = NULL;
    for (int i = 0; i < extra.pack->numfiles; ++i) {
        const char *path = extra.pack->buildBuffer[i].name;
        if (!strncmp(path, "pp/fonts/", 9) && !Q_stricmp(COM_GetExtension(path), "ttf")) font = path;
    }
    assert(font || atoi(argv[5]) == 0);
    if (!font) font = "pp/fonts/absent.ttf";
    fs_searchpaths = &extra;
    fs_debug = &debug;
    fs_serverPaks[0] = extra.pack->checksum ^ 1; // Unrelated server content.
    fs_serverPaks[1] = extra.pack->checksum;
    for (int i = 0; i < ARRAY_LEN(states); ++i) {
        int allow = states[i].allowExtra;
        fs_numServerPaks = states[i].numPaks;
        assert(FS_PakIsPure(extra.pack) == allow);
        CG_PPResetMedia();
        Q_strncpyz(pp_cross.string, "pp/cross/diamond.tga", sizeof(pp_cross.string));
        Q_strncpyz(pp_font.string, font, sizeof(pp_font.string));
        assert(PP_Crosshair() == (allow && FS_FileIsInPAK(pp_cross.string, NULL) == 1 ? 3 : 2));
        assert(PP_Font() == (allow && atoi(argv[5]) ? 5 : -1));
        assert(!strcmp(pp_font.string, font) && !strcmp(pp_cross.string, "pp/cross/diamond.tga"));
        Q_strncpyz(pp_cross.string, "pp/cross/missing_image.tga", sizeof(pp_cross.string));
        pp_cross.modificationCount++;
        assert(!PP_Crosshair());
        for (int j = 0; j < ARRAY_LEN(bgPPReticles); ++j) {
            Q_strncpyz(pp_cross.string, bgPPReticles[j].path, sizeof(pp_cross.string));
            pp_cross.modificationCount++;
            assert(PP_Crosshair() == 2);
        }
        for (int j = 0; j < ARRAY_LEN(bgPPFonts); ++j) {
            Q_strncpyz(pp_font.string, bgPPFonts[j].path, sizeof(pp_font.string));
            pp_font.modificationCount++;
            assert(PP_Font() == 4);
        }
        checkMedia(states[i].label, allow * atoi(argv[3]), allow * atoi(argv[4]), allow * atoi(argv[5]));
        for (int j = 0; j < extra.pack->numfiles; ++j) {
            const char *path = extra.pack->buildBuffer[j].name;
            if (!strncmp(path, "pp/", 3) && path[strlen(path) - 1] != '/')
                checkRead(path, allow);
        }
    }
    FS_FreePak(extra.pack);
    FS_FreePak(builtin.pack);
    puts("PASS native media reads, optional PK3 filtering, picker catalogs and reconnects");
}
