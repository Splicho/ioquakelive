// SPDX-License-Identifier: GPL-2.0-or-later

// Keep the unfiltered index independent of search results. The game module
// uses the same catalog, so choosing a filtered item keeps its console ID.
static bgHitLibrary_t ppCatalog;
static struct {
    char title[MAX_QPATH + 12], id[12];
} ppHitNames[BG_HIT_MAX_FILES];
static char ppToneIds[ARRAY_LEN(bgPPTones)][12];
static int ppSoundCount;
typedef struct {
    char path[MAX_QPATH], title[MAX_QPATH];
} ppMediaFile_t;
static ppMediaFile_t ppFontFiles[PP_MAX_FONTS], ppCrossFiles[PP_MAX_CROSSES];
static int ppFontCount, ppCrossCount;
static qhandle_t ppCrossPreview;
static const char *ppCrossSubstitute;

static void PP_RefreshSounds(const char *filter) {
    int i;
    ppSoundCount = ARRAY_LEN(stOpts_cg_hitbeep);
    memcpy(ppSounds, stOpts_cg_hitbeep, sizeof(stOpts_cg_hitbeep));
    for (i = 0; i < ARRAY_LEN(bgPPTones); ++i) {
        if (!*ppToneIds[i] || (*filter && !Q_stristr(bgPPTones[i].label, filter) &&
            !Q_stristr(ppToneIds[i], filter))) continue;
        ppSounds[ppSoundCount].label = bgPPTones[i].label;
        ppSounds[ppSoundCount++].value = ppToneIds[i];
    }
    for (i = 0; i < ppCatalog.count; ++i) {
        if (*filter && !Q_stristr(ppHitNames[i].title, filter) &&
            !Q_stristr(ppCatalog.paths[i] + sizeof("pp/sounds/") - 1, filter)) continue;
        ppSounds[ppSoundCount].label = ppHitNames[i].title;
        ppSounds[ppSoundCount++].value = ppHitNames[i].id;
    }
}

static void PP_LoadSounds(void) {
    char filter[ST_MAX_INPUT + 1];
    int i;
    BG_LoadHitLibrary(&ppCatalog);
    for (i = 0; i < ARRAY_LEN(bgPPTones); ++i) {
        ppToneIds[i][0] = 0;
        if (BG_PPFileSize(bgPPTones[i].path) > 44)
            Com_sprintf(ppToneIds[i], sizeof(ppToneIds[i]), "%i", BG_PP_HIT_FIRST + i);
    }
    for (i = 0; i < ppCatalog.count; ++i) {
        char name[MAX_QPATH], *q;
        COM_StripExtension(ppCatalog.paths[i] + sizeof("pp/sounds/") - 1, name, sizeof(name));
        for (q = name; *q; ++q) if (*q == '_') *q = ' ';
        Com_sprintf(ppHitNames[i].id, sizeof(ppHitNames[i].id), "%i", BG_HIT_FIRST + i);
        Com_sprintf(ppHitNames[i].title, sizeof(ppHitNames[i].title), "%i  %s", BG_HIT_FIRST + i, name);
    }
    trap_Cvar_VariableStringBuffer("ui_ppSearch", filter, sizeof(filter));
    PP_RefreshSounds(filter);
}

static const char *PP_SoundLabel(int style) {
    if (style >= 0 && style < ARRAY_LEN(stOpts_cg_hitbeep)) return stOpts_cg_hitbeep[style].label;
    if (style >= BG_HIT_FIRST && style < BG_HIT_FIRST + ppCatalog.count)
        return ppHitNames[style - BG_HIT_FIRST].title;
    if (style >= BG_PP_HIT_FIRST && style <= BG_PP_HIT_LAST && *ppToneIds[style - BG_PP_HIT_FIRST])
        return bgPPTones[style - BG_PP_HIT_FIRST].label;
    return "QC (sound unavailable)";
}

static void PP_PreviewSound(int style) {
    const char *file;
    sfxHandle_t hit;
    float volume = 1.0f;
    if (style >= BG_HIT_FIRST || trap_Cvar_VariableValue("pp_hitMode")) {
        char setting[32];
        trap_Cvar_VariableStringBuffer("pp_hitVolume", setting, sizeof(setting));
        if (setting[0]) volume = atof(setting) * 0.01f;
        if (!(volume > 0)) return;
        if (volume > 2) volume = 2;
    }
    if (style >= BG_PP_HIT_FIRST) {
        if (style > BG_PP_HIT_LAST || !*ppToneIds[style - BG_PP_HIT_FIRST]) return;
        file = bgPPTones[style - BG_PP_HIT_FIRST].path;
    } else if (style >= BG_HIT_FIRST) {
        if (style >= BG_HIT_FIRST + ppCatalog.count) return;
        file = ppCatalog.paths[style - BG_HIT_FIRST];
    } else {
        bgHitBeep_t beep = BG_HitBeep(style, 0, 6);
        if (beep.bank < 0) return;
        file = BG_HitBeepFile(beep.bank, beep.pitch);
    }
    hit = trap_S_RegisterSound(file, qfalse);
    if (hit) trap_S_StartLocalSoundVolume(hit, CHAN_LOCAL_SOUND, volume);
}

static int PP_MediaOrder(const void *a, const void *b) {
    return Q_stricmp(((const ppMediaFile_t *)a)->title, ((const ppMediaFile_t *)b)->title);
}

static int PP_LoadMedia(const char *dir, const char *ext, ppMediaFile_t *files, int capacity,
                        stOption_t *options, const bgPPAsset_t *builtins, int numBuiltins) {
    static char list[MAX(PP_MAX_FONTS, PP_MAX_CROSSES) * MAX_QPATH];
    int n = trap_FS_GetFileList(dir, ext, list, sizeof(list));
    int i, count = 0, next = 1;
    char *p = list;
    for (i = 0; i < n && count < capacity; ++i, p += strlen(p) + 1) {
        ppMediaFile_t *file = &files[count];
        char *q;
        if (!*p || strpbrk(p, "/\\\";\r\n") || strstr(p, "..") ||
            strlen(p) + strlen(dir) + 2 > MAX_QPATH || Q_stricmp(COM_GetExtension(p), ext + 1)) continue;
        Com_sprintf(file->path, sizeof(file->path), "%s/%s", dir, p);
        COM_StripExtension(p, file->title, sizeof(file->title));
        for (q = file->title; *q; ++q) if (*q == '_') *q = ' ';
        count++;
    }
    qsort(files, count, sizeof(files[0]), PP_MediaOrder);
    options[0].label = "Game";
    options[0].value = "";
    for (i = 0; i < numBuiltins; ++i) {
        if (BG_PPFileSize(builtins[i].path) <= 0) continue;
        options[next].label = builtins[i].label;
        options[next++].value = builtins[i].path;
    }
    for (i = 0; i < count; ++i) {
        options[next].label = files[i].title;
        options[next++].value = files[i].path;
    }
    return next;
}

static void PP_UpdateCrossPreview(void) {
    const bgPPAsset_t *fallback;
    int i;
    ppCrossPreview = 0;
    ppCrossSubstitute = NULL;
    trap_Cvar_VariableStringBuffer("pp_cross", ppPreviewPath, sizeof(ppPreviewPath));
    if (!*ppPreviewPath) return;
    for (i = 1; i < ppCrossCount; ++i) {
        if (!Q_stricmp(ppCrosses[i].value, ppPreviewPath)) {
            ppCrossPreview = trap_R_RegisterShaderNoMip(ppCrosses[i].value);
            return;
        }
    }
    fallback = BG_PPReticleFallback(ppPreviewPath);
    if (fallback && BG_PPFileSize(fallback->path) > 0) {
        ppCrossPreview = trap_R_RegisterShaderNoMip(fallback->path);
        if (ppCrossPreview) ppCrossSubstitute = fallback->label;
    }
}

static int PP_OptionCount(const stCvar_t *cv) {
    if (cv->options == ppSounds) return ppSoundCount;
    if (cv->options == ppFonts) return ppFontCount;
    if (cv->options == ppCrosses) return ppCrossCount;
    return cv->numOptions;
}

static float PP_DegreesPerCm(void) {
    float dpi = trap_Cvar_VariableValue("pp_dpi");
    float yaw = fabs(trap_Cvar_VariableValue("m_yaw"));
    float cpi = trap_Cvar_VariableValue("m_cpi");
    if (dpi <= 0 || yaw <= 0) return 0;
    return cpi > 0 ? yaw * dpi / (0.022f * cpi) : yaw * dpi / 2.54f;
}

static void PP_UpdateCm(void) {
    float rate = PP_DegreesPerCm() * trap_Cvar_VariableValue("sensitivity");
    trap_Cvar_Set("ui_ppCm", rate > 0 ? va("%.3f", 360.0f / rate) : "");
}

static void PP_OpenPage(void) {
    if (st.tab == ST_TAB_PP) {
        int page = (int)trap_Cvar_VariableValue("ui_ppPage");
        trap_Cvar_Set("ui_ppPage", va("%i", page >= 0 && page < ARRAY_LEN(ppPages) ? page : 0));
        trap_Cvar_Set("ui_ppReload", "0");
    } else if (st.tab == ST_TAB_SOUND) {
        PP_LoadSounds();
    } else if (st.tab == ST_TAB_HUD) {
        ppFontCount = PP_LoadMedia("pp/fonts", ".ttf", ppFontFiles, ARRAY_LEN(ppFontFiles),
                                   ppFonts, bgPPFonts, ARRAY_LEN(bgPPFonts));
    } else if (st.tab == ST_TAB_CROSSHAIR) {
        ppCrossCount = PP_LoadMedia("pp/cross", ".tga", ppCrossFiles, ARRAY_LEN(ppCrossFiles),
                                    ppCrosses, bgPPReticles, ARRAY_LEN(bgPPReticles));
        PP_UpdateCrossPreview();
    } else if (st.tab == ST_TAB_INPUT) {
        PP_UpdateCm();
    }
    ST_ReadAll();
}

static void PP_Set(int index, const char *value) {
    const char *name = stCvars[index].cvar;
    if (!Q_stricmp(name, "ui_ppPage")) {
        st.scroll[ST_TAB_PP] = 0;
    } else if (!Q_stricmp(name, "cg_hitBeep")) {
        PP_PreviewSound(atoi(value));
        return;
    } else if (!Q_stricmp(name, "pp_cross")) {
        PP_UpdateCrossPreview();
        return;
    } else if (!Q_stricmp(name, "ui_ppSearch")) {
        PP_RefreshSounds(value);
        return;
    } else if (!Q_stricmp(name, "ui_ppReload")) {
        if (atoi(value)) trap_Cmd_ExecuteText(EXEC_APPEND, "vid_restart\n");
        trap_Cvar_Set(name, "0");
    } else if (!Q_stricmp(name, "cg_forceEnemySkin")) {
        trap_Cvar_Set("cg_fullbright", "0");
        // None must also clear a legacy suffix such as keel/bright.
        if (!*value) {
            char model[MAX_QPATH], *slash;
            trap_Cvar_VariableStringBuffer("cg_forceEnemyModel", model, sizeof(model));
            slash = strchr(model, '/');
            if (slash && slash != model) {
                *slash = '\0';
                trap_Cvar_Set("cg_forceEnemyModel", model);
            }
        }
    } else if (!Q_stricmp(name, "cg_deferPlayers") && !atoi(value)) {
        uiClientState_t state;
        trap_GetClientState(&state);
        if (state.connState == CA_ACTIVE) trap_Cmd_ExecuteText(EXEC_APPEND, "loaddeferred\n");
    } else if (!Q_stricmp(name, "ui_ppCm")) {
        float cm = atof(value), rate = PP_DegreesPerCm();
        if (cm >= 0.5f && cm <= 2000 && rate > 0)
            trap_Cvar_Set("sensitivity", va("%.8g", 360.0f / (cm * rate)));
        PP_UpdateCm();
    } else if (!Q_stricmp(name, "sensitivity") || !Q_stricmp(name, "pp_dpi") || !Q_stricmp(name, "m_cpi")) {
        PP_UpdateCm();
    } else {
        return;
    }
    ST_ReadAll();
}
