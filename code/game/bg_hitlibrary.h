// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef BG_HITLIBRARY_H
#define BG_HITLIBRARY_H

// UI and cgame must assign the same numeric cg_hitBeep to each local WAV.
// Keep the stock IDs independent of which files are installed.
#define BG_HIT_FIRST 11
#define BG_HIT_MAX_FILES 1024
typedef struct {
    int count;
    char paths[BG_HIT_MAX_FILES][MAX_QPATH];
} bgHitLibrary_t;

static int BG_CompareHitFiles(const void *a, const void *b) {
    const char *left = *(const char *const *)a;
    const char *right = *(const char *const *)b;
    int order = Q_stricmp(left, right);
    return order ? order : strcmp(left, right);
}

static void BG_LoadHitLibrary(bgHitLibrary_t *lib) {
    static const char prefix[] = "pp/sounds/";
    static const char allowed[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-";
    // Sort before capping the library, independent of pack enumeration order.
    // FS_ListFilteredFiles returns at most 4095 names.
    static char list[4096 * MAX_QPATH + 2];
    static const char *files[4096];
    const char *p = list;
    int n = trap_FS_GetFileList("pp/sounds", ".wav", list, sizeof(list));
    int i, valid = 0;

    lib->count = 0;
    for (i = 0; i < n && valid < (int)ARRAY_LEN(files) && p < list + sizeof(list); ++i) {
        const char *name = p;
        const char *end = memchr(name, '\0', list + sizeof(list) - name);
        size_t len;
        if (!end) break;
        p = end + 1;
        len = end - name;
        // Only the importer's flat filenames, with no paths or commands.
        if (len <= 4 || len + sizeof(prefix) > MAX_QPATH ||
            Q_stricmp(end - 4, ".wav") || strspn(name, allowed) != len - 4) continue;
        files[valid++] = name;
    }
    qsort(files, valid, sizeof(files[0]), BG_CompareHitFiles);
    for (i = 0; i < valid && lib->count < BG_HIT_MAX_FILES; ++i) {
        char *dest;
        if (i && !Q_stricmp(files[i], files[i - 1])) continue;
        dest = lib->paths[lib->count++];
        memcpy(dest, prefix, sizeof(prefix) - 1);
        memcpy(dest + sizeof(prefix) - 1, files[i], strlen(files[i]) + 1);
    }
}
#endif
