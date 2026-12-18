// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise actual menu changes with a small in-memory cvar store and sound recorder.
#include "../code/ui/ui_settings.c"
#include "../code/ui/ui_home.c"
#include "../code/ui/ui_web.c"
#include <assert.h>
#include <stdio.h>
uiInfo_t uiInfo;
static connstate_t connection = CA_DISCONNECTED;
static uiMenuCommand_t destination;
static menuDef_t overlay, frontEnd;
static itemDef_t settingsControl;
static struct {
    char name[64], value[256];
} cvars[128];
static int n = 0, writes = 0;
static const char *get(const char *name) {
    for (int i = 0; i < n; ++i)
        if (!Q_stricmp(cvars[i].name, name))
            return cvars[i].value;
    return "";
}
void trap_Cvar_Set(const char *name, const char *value) {
    int i;
    ++writes;
    for (i = 0; i < n; ++i)
        if (!Q_stricmp(cvars[i].name, name))
            break;
    if (i == n) {
        assert(n < 128);
        Q_strncpyz(cvars[n].name, name, 64);
        ++n;
    }
    Q_strncpyz(cvars[i].value, value, 256);
}
float trap_Cvar_VariableValue(const char *name) { return atof(get(name)); }
void trap_Cvar_VariableStringBuffer(const char *name, char *buf, int len) { Q_strncpyz(buf, get(name), len); }
void trap_GetClientState(uiClientState_t *state) { state->connState = connection; }
void _UI_SetActiveMenu(uiMenuCommand_t menu) { destination = menu; }
void Menus_CloseAll(void) { destination = UIMENU_NONE; }
menuDef_t *Menus_ActivateByName(const char *name) {
    assert(!strcmp(name, "main"));
    destination = UIMENU_MAIN;
    return NULL;
}
menuDef_t *Menus_FindByName(const char *name) {
    if (!strcmp(name, "settings_ingame")) return &overlay;
    assert(!strcmp(name, "settings"));
    return &frontEnd;
}
itemDef_t *Menu_FindItemByName(menuDef_t *menu, const char *name) {
    assert(menu == (overlay.window.flags & WINDOW_VISIBLE ? &overlay : &frontEnd));
    assert(!strcmp(name, "settings"));
    return &settingsControl;
}
qboolean trap_Key_IsDown(int key) { return qfalse; }
void trap_Key_SetBinding(int key, const char *binding) { assert(0); }
void trap_GetClipboardData(char *buf, int size) { assert(0); }
void trap_SetClipboardData(const char *text) { assert(0); }
void trap_Cvar_Reset(const char *name) { assert(0); }
void trap_R_Font_TextExtents(const char *s, int start, int font, float scale, int limit, float *extents) { assert(0); }
void trap_SteamFriendAction(int index, int action) { assert(0); }
void trap_Sys_OpenURL(const char *url) { assert(0); }
void UI_Browser_ShowGameInfo(const char *address, const char *name) { assert(0); }
void UI_Stats_Show(const char *steamId) { assert(0); }
void UI_HudEditor_Start(void) { assert(0); }
void trap_Key_GetBindingBuf(int k, char *buf, int n) { *buf = 0; }
void trap_Key_KeynumToStringBuf(int k, char *buf, int n) { *buf = 0; }
void trap_Cmd_ExecuteText(int when, const char *text) { assert(0); }
static char crossPath[MAX_QPATH];
static smRect_t crossRect;
static vec4_t crossColor;
static int packPresent = 1, useDiamond;
static const char *missingFile;
static fileHandle_t openFile;

// Model real, closable VFS reads for built-ins, separately from the optional
// catalog. Metadata-only probes must not be used to decide availability.
int trap_FS_FOpenFile(const char *name, fileHandle_t *file, fsMode_t mode) {
    assert(file && mode == FS_READ && !openFile);
    *file = 0;
    if (missingFile && !strcmp(name, missingFile)) return -1;
    if (!strncmp(name, "pp/", 3) && !packPresent) return -1;
    *file = openFile = 42;
    return 4096;
}
void trap_FS_FCloseFile(fileHandle_t file) {
    assert(file && openFile == file);
    openFile = 0;
}
qhandle_t trap_R_RegisterShaderNoMip(const char *name) {
    if (strncmp(name, "pp/cross/", 9) && strncmp(name, "gfx/pp/", 7)) return 0;
    assert(packPresent || strncmp(name, "pp/", 3));
    assert(!missingFile || strcmp(name, missingFile));
    Q_strncpyz(crossPath, name, sizeof(crossPath));
    return 432;
}
const vec4_t *UI_CrosshairPalette(void) {
    static const vec4_t palette[26] = {{0, 1, 0, 1}};
    return palette;
}
void trap_R_SetColor(const float *rgba) {
    if (rgba) Vector4Copy(rgba, crossColor);
}
void trap_R_DrawStretchPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t image) {
    assert(image == 432);
    crossRect = SM_R(x, y, w, h);
}
static int played;
static char sound[MAX_QPATH];
static float lastVolume;
void trap_S_StartLocalSoundVolume(sfxHandle_t sfx, int c, float volume) {
    assert(sfx == 123 && c == CHAN_LOCAL_SOUND);
    lastVolume = volume;
    ++played;
}
sfxHandle_t trap_S_RegisterSound(const char *n, qboolean c) {
    assert(packPresent || strncmp(n, "pp/", 3));
    assert(!missingFile || strcmp(n, missingFile));
    Q_strncpyz(sound, n, sizeof(sound));
    return 123;
}
void Com_Error(int code, const char *fmt, ...) { abort(); }
void Com_Printf(const char *fmt, ...) {}
static int findRow(int tab, const char *name) {
    for (int i = 0; i < ST_NUM_CVARS; ++i)
        if (stCvars[i].tab == tab && stCvars[i].cvar && !Q_stricmp(stCvars[i].cvar, name))
            return i;
    assert(0);
    return -1;
}

enum { FILES = 606, FIRST = 11, CROSSES = 74,
       TONES = ARRAY_LEN(bgPPTones), RETICLES = ARRAY_LEN(bgPPReticles), FONTS = ARRAY_LEN(bgPPFonts) };

// Catalogs arrive in reverse order. Numeric hit IDs must be assigned
// after sorting, independent of the filesystem's enumeration order.
int trap_FS_GetFileList(const char *path, const char *extension, char *list, int size) {
    int sounds = !strcmp(path, "pp/sounds");
    int crosses = !strcmp(path, "pp/cross");
    int count = crosses ? CROSSES : FILES;
    assert(sounds || crosses || !strcmp(path, "pp/fonts"));
    assert(!strcmp(extension, sounds ? ".wav" : crosses ? ".tga" : ".ttf"));
    list[0] = '\0';
    if (!packPresent) return 0;
    for (int i = count; i > 0; --i) {
        int len = crosses && useDiamond && i == CROSSES ? snprintf(list, size, "diamond.tga")
            : snprintf(list, size, "%s_%03d%s", sounds ? "beep" : crosses ? "cross" : "font", i, extension);
        assert(len > 0 && len + 1 < size);
        size -= len + 1;
        list += len + 1;
    }
    list[0] = '\0';
    return count;
}

static void selectOption(int row, int index) {
    assert(index >= 0 && index < ST_OptionCount(row));
    ST_Set(row, stCvars[row].options[index].value);
    ST_OpenSelect(row);
    assert(st.selectFocus == index);
    if (stCvars[row].options == ppSounds || stCvars[row].options == ppFonts || stCvars[row].options == ppCrosses)
        assert(st.selectScroll == MAX(0, index - 2) * STR_OPTION_H);
}

static void checkSoundMenu(void) {
    const char *expect[] = {"", "hit1.ogg", "hit0.ogg", "hit3.ogg", "hit25.wav", "hit100.wav",
                            "hit25QC.wav", "hit100QC.wav", "damage_qc25.wav", "damage_qc100.wav",
                            "damage_qc25.wav"};
    int row = findRow(ST_TAB_SOUND, "cg_hitBeep");
    int search = findRow(ST_TAB_SOUND, "ui_ppSearch");
    st.tab = ST_TAB_SOUND;
    PP_OpenPage();
    assert(!played && ST_OptionCount(row) == FIRST + TONES + FILES);
    for (int i = 0; i < FIRST + FILES; ++i) {
        char id[12], path[MAX_QPATH];
        snprintf(id, sizeof(id), "%d", i);
        if (i < FIRST) snprintf(path, sizeof(path), "sound/feedback/%s", expect[i]);
        else snprintf(path, sizeof(path), "pp/sounds/beep_%03d.wav", i - FIRST + 1);
        played = 0;
        int option = i < FIRST ? i : i + TONES;
        selectOption(row, option);
        assert(!strcmp(get("cg_hitBeep"), id));
        assert(!strcmp(ST_Shown(row), stCvars[row].options[option].label));
        assert(played == (i > 0));
        if (i) assert(!strcmp(sound, path) && lastVolume == 1.0f);
    }

    // Hiding the selection with a search must preserve the displayed ID and
    // must not preview anything until the user makes a selection.
    played = 0;
    ST_Set(search, "no matches");
    assert(!played && ST_OptionCount(row) == FIRST);
    assert(!strcmp(get("cg_hitBeep"), "616") && !strcmp(ST_Shown(row), "616  beep 606"));
    ST_Set(search, "BEEP 60");
    assert(ST_OptionCount(row) == FIRST + 7);
    for (int i = 0; i < 7; ++i) {
        char path[MAX_QPATH];
        snprintf(path, sizeof(path), "pp/sounds/beep_%03d.wav", 600 + i);
        selectOption(row, FIRST + i);
        assert(atoi(get("cg_hitBeep")) == 610 + i && played == i + 1);
        assert(!strcmp(sound, path));
    }
    ST_Set(search, "beep_303");
    assert(ST_OptionCount(row) == FIRST + 1);
    selectOption(row, FIRST);
    assert(!strcmp(get("cg_hitBeep"), "313") && !strcmp(sound, "pp/sounds/beep_303.wav"));
    ST_Set(search, "");
    ST_OpenSelect(row);
    assert(st.selectFocus == 313 + TONES && ST_OptionCount(row) == FIRST + TONES + FILES);

    played = 0;
    packPresent = 0;
    PP_OpenPage();
    assert(ST_OptionCount(row) == FIRST + TONES && !strcmp(ST_Shown(row), "QC (sound unavailable)"));
    assert(!strcmp(get("cg_hitBeep"), "313") && !played);
    ST_Set(row, "616");
    assert(!played);
    selectOption(row, 1);
    assert(played == 1 && !strcmp(sound, "sound/feedback/hit1.ogg"));
    packPresent = 1;
    PP_OpenPage();
    assert(ST_OptionCount(row) == FIRST + TONES + FILES && played == 1);
    puts("PASS built-in IDs 0-10, all imported previews 11-616, filtered IDs and missing pack");
}

static void checkPreviewVolume(void) {
    int timing = findRow(ST_TAB_SOUND, "pp_hitMode");
    int gain = findRow(ST_TAB_SOUND, "pp_hitVolume");
    int style = findRow(ST_TAB_SOUND, "cg_hitBeep");
    const int examples[] = {1, FIRST + 1, 616 + TONES};
    selectOption(timing, 2);
    for (int i = 0; i < ARRAY_LEN(examples); ++i) {
        played = 0;
        ST_Set(gain, "100");
        selectOption(style, examples[i]);
        assert(played == 1 && lastVolume == 1.0f);
        ST_Set(gain, "150");
        selectOption(style, examples[i]);
        assert(played == 2 && lastVolume == 1.5f);
        ST_Set(gain, "0");
        selectOption(style, examples[i]);
        assert(played == 2);
    }
    selectOption(timing, 0);
    played = 0;
    selectOption(style, 1);
    assert(played == 1 && lastVolume == 1.0f);
    puts("PASS built-in and imported preview gain at 100%, 150% and muted, stock volume in Game");
}

static void checkHud(void) {
    int choice = findRow(ST_TAB_HUD, "cg_drawFPS");
    int font = findRow(ST_TAB_HUD, "pp_font");
    st.tab = ST_TAB_HUD;
    PP_OpenPage();
    assert(ST_OptionCount(choice) == 5);
    for (int i = 0; i < 5; ++i) {
        selectOption(choice, i);
        assert(atoi(get("cg_drawFPS")) == i);
    }
    assert(ST_OptionCount(findRow(ST_TAB_HUD, "pp_accuracy")) == 4);
    assert(stCvars[findRow(ST_TAB_HUD, "pp_hideName")].widget == ST_BOOL);
    assert(ST_OptionCount(font) == FILES + FONTS + 1);
    for (int i = 1; i <= FILES; ++i) {
        char path[MAX_QPATH], label[MAX_QPATH];
        snprintf(path, sizeof(path), "pp/fonts/font_%03d.ttf", i);
        snprintf(label, sizeof(label), "font %03d", i);
        selectOption(font, FONTS + i);
        assert(!strcmp(get("pp_font"), path) && !strcmp(ST_Shown(font), label));
    }
    packPresent = 0;
    PP_OpenPage();
    assert(ST_OptionCount(font) == FONTS + 1 && !strcmp(ST_Shown(font), "Game (font unavailable)"));
    assert(!strcmp(get("pp_font"), "pp/fonts/font_606.ttf"));
    selectOption(font, 0);
    assert(!*get("pp_font"));
    packPresent = 1;
    PP_OpenPage();
    assert(ST_OptionCount(font) == FILES + FONTS + 1);
    puts("PASS HUD accuracy, combat name, five FPS modes, sorted TTF list and Game fallback");
}

static void checkCrosshair(void) {
    int image = findRow(ST_TAB_CROSSHAIR, "pp_cross");
    int size = findRow(ST_TAB_CROSSHAIR, "pp_crossSize");
    int own = findRow(ST_TAB_CROSSHAIR, "pp_crossOwn");
    smRect_t box = SM_R(0, 0, 200, 100);
    st.tab = ST_TAB_CROSSHAIR;
    trap_Cvar_Set("cg_crosshairStyle", "1");
    trap_Cvar_Set("cg_drawCrosshair", "7");
    PP_OpenPage();
    assert(ST_OptionCount(image) == CROSSES + RETICLES + 1 && !strcmp(ST_Shown(image), "Game"));
    assert(stCvars[size].min == 1 && stCvars[size].max == 200 && stCvars[own].widget == ST_BOOL);
    for (int i = 1; i <= CROSSES; ++i) {
        char path[MAX_QPATH], label[MAX_QPATH];
        snprintf(path, sizeof(path), "pp/cross/cross_%03d.tga", i);
        snprintf(label, sizeof(label), "cross %03d", i);
        selectOption(image, RETICLES + i);
        assert(!strcmp(get("pp_cross"), path) && !strcmp(ST_Shown(image), label));
        assert(ppCrossPreview == 432 && !strcmp(crossPath, path));
    }
    smScale = 1;
    uiInfo.uiDC.glconfig.vidWidth = 1920;
    trap_Cvar_Set("cg_crosshairBrightness", "0.5");
    trap_Cvar_Set("cg_crosshairColor", "1");
    ST_Set(size, "24");
    ST_Set(own, "1");
    ST_DrawImportedCrosshair(&box, 1, NULL);
    assert(crossRect.x == 64 && crossRect.y == 14 && crossRect.w == 72 && crossRect.h == 72);
    assert(crossColor[0] == 0.5f && crossColor[1] == 0.5f && crossColor[2] == 0.5f && crossColor[3] == 1);
    ST_Set(own, "0");
    ST_DrawImportedCrosshair(&box, 4, NULL);
    assert(crossRect.x == 0 && crossRect.y == 0 && crossRect.w == 200 && crossRect.h == 100);
    assert(crossColor[0] == 0 && crossColor[1] == 0.5f && crossColor[2] == 0);
    packPresent = 0;
    PP_OpenPage();
    assert(!ppCrossPreview && ST_OptionCount(image) == RETICLES + 1);
    assert(!strcmp(ST_Shown(image), "Game (image unavailable)"));
    packPresent = 1;
    PP_OpenPage();
    assert(ppCrossPreview == 432);
    selectOption(image, 0);
    assert(!ppCrossPreview && !*get("pp_cross"));
    assert(!strcmp(get("cg_crosshairStyle"), "1") && !strcmp(get("cg_drawCrosshair"), "7"));
    puts("PASS all 74 imported crosshairs, 1:1 size, 4x clipping, colors, missing pack and Game fallback");
}

static void checkPages(void) {
    const char *rows[] = {"pp_pacing", "pp_portCheck", "pp_box", "pp_beam"};
    int page = findRow(ST_TAB_PP, "ui_ppPage");
    for (int i = 0; i < ST_NUM_CVARS; ++i) {
        if (stCvars[i].tab != ST_TAB_PP || !stCvars[i].cvar) continue;
        for (int j = 0; j < ST_NUM_CVARS; ++j)
            if (i != j && stCvars[j].cvar)
                assert(Q_stricmp(stCvars[i].cvar, stCvars[j].cvar));
    }
    st.tab = ST_TAB_PP;
    PP_OpenPage();
    assert(ST_OptionCount(page) == ARRAY_LEN(rows));
    for (int i = 0; i < ARRAY_LEN(rows); ++i) {
        selectOption(page, i);
        for (int j = 0; j < ARRAY_LEN(rows); ++j)
            assert(ST_InTab(findRow(ST_TAB_PP, rows[j])) == (i == j));
    }
    assert(ST_OptionCount(findRow(ST_TAB_PP, "pp_pacing")) == 4);
    assert(ST_OptionCount(findRow(ST_TAB_PP, "pp_portCheck")) == 3);
    assert(stCvars[findRow(ST_TAB_PP, "cl_timeNudge")].min == -20);
    assert(stCvars[findRow(ST_TAB_PP, "cl_autoTimeNudge")].widget == ST_BOOL);
    assert(stCvars[findRow(ST_TAB_PP, "cl_packetdup")].max == 5);
    assert(ST_OptionCount(findRow(ST_TAB_PP, "pp_box")) == 6);
    assert(ST_OptionCount(findRow(ST_TAB_PP, "pp_material")) == 4);
    assert(ST_OptionCount(findRow(ST_TAB_SOUND, "pp_hitMode")) == 4);
    puts("PASS four distinct ++ pages, unique settings, retained network and player options");
}

static void checkTeam(void) {
    const char *model = "cg_forceEnemyModel", *skin = "cg_forceEnemySkin", *fb = "cg_fullbright";
    const char *models[] = {"santa", "keel"};
    int m = findRow(ST_TAB_TEAM, model), s = findRow(ST_TAB_TEAM, skin);
    st.tab = ST_TAB_TEAM;
    trap_Cvar_Set(model, "keel/bright");
    trap_Cvar_Set(skin, "bright");
    trap_Cvar_Set(fb, "1");
    writes = 0;
    PP_OpenPage();
    assert(!writes && !strcmp(ST_Shown(s), "Fullbright"));
    ST_Set(findRow(ST_TAB_PP, "pp_outlineWidth"), "3");
    assert(!strcmp(get(fb), "1") && !strcmp(get(model), "keel/bright") && !strcmp(get(skin), "bright"));
    ST_Set(s, "");
    assert(!strcmp(get(fb), "0") && !strcmp(get(model), "keel") && !*get(skin));
    trap_Cvar_Set(model, "santa/sport");
    ST_ReadAll();
    assert(!strcmp(ST_Shown(s), "Sport"));

    for (int i = 0; i < ARRAY_LEN(models); ++i) {
        char alias[MAX_QPATH];
        ST_OpenChooser(m);
        st.pickModel = ST_ParseModel(models[i], alias, sizeof(alias));
        assert(!strcmp(stModels[st.pickModel].model, models[i]));
        assert(st.pickSkinRow == s && ST_PickSkinCount() == 8);
        ST_ConfirmChooser();
        assert(!strcmp(get(model), models[i]));
        for (int k = 0; k < ST_OptionCount(s); ++k) {
            const char *value = stCvars[s].options[k].value;
            trap_Cvar_Set(fb, "1");
            selectOption(s, k);
            assert(!strcmp(get(skin), value) && !strcmp(get(fb), "0"));
            assert(!strcmp(get(model), models[i]));
        }
        ST_Set(s, "bright");
        assert(!strcmp(ST_Shown(s), "Bright"));
    }
    puts("PASS native Team chooser, Santa and Keel, eight skins, fullbright and legacy aliases");
}

static void click(int type, int index) {
    smNumHits = 0;
    smMX = smMY = 5;
    SM_Hit(0, 0, 10, 10, type, index, NULL);
    SM_EndFrame();
    assert(UI_Settings_HandleKey(K_MOUSE1));
}

static void clickChoice(int row, int index) {
    assert(connection == CA_ACTIVE && st.tab == stCvars[row].tab);
    assert(index >= 0 && index < ST_OptionCount(row));
    click(ST_HIT_SELECT, row);
    assert(st.select == row);
    click(ST_HIT_OPTION, index);
    assert(st.select == -1);
    assert(!strcmp(get(stCvars[row].cvar), stCvars[row].options[index].value));
    assert(!strcmp(ST_Shown(row), stCvars[row].options[index].label));
}

static void checkConnectedMedia(void) {
    int style = findRow(ST_TAB_SOUND, "cg_hitBeep");
    int search = findRow(ST_TAB_SOUND, "ui_ppSearch");
    int image = findRow(ST_TAB_CROSSHAIR, "pp_cross");
    int font = findRow(ST_TAB_HUD, "pp_font");
    connection = CA_ACTIVE;
    overlay.window.flags = WINDOW_VISIBLE;
    UI_Settings_Open();
    trap_Cvar_Set("pp_hitVolume", "150");
    trap_Cvar_Set("pp_hitMode", "2");
    useDiamond = 1;
    for (int optional = 0; optional <= 1; ++optional) {
        packPresent = optional;
        played = 0;
        click(ST_HIT_TAB, ST_TAB_SOUND);
        assert(ST_OptionCount(style) == FIRST + TONES + optional * FILES && !played);
        for (int i = 0; i < TONES; ++i) {
            clickChoice(style, FIRST + i);
            assert(atoi(get("cg_hitBeep")) == 1035 + i);
            assert(played == i + 1 && lastVolume == 1.5f && !strcmp(sound, bgPPTones[i].path));
        }
        ST_Set(search, "perC");
        assert(ST_OptionCount(style) == FIRST + 1 && played == TONES);
        clickChoice(style, FIRST);
        assert(!strcmp(get("cg_hitBeep"), "1036") && !strcmp(sound, "sound/feedback/pp/perc808.wav"));
        ST_Set(search, "1035");
        assert(ST_OptionCount(style) == FIRST + 1 && !strcmp(ST_Shown(style), "++ 808 Perc"));
        clickChoice(style, FIRST);
        assert(!strcmp(get("cg_hitBeep"), "1035") && !strcmp(sound, "sound/feedback/pp/pulse.wav"));
        ST_Set(search, "");
        clickChoice(style, 6);
        assert(!strcmp(sound, "sound/feedback/hit25QC.wav") && played == TONES + 3);

        click(ST_HIT_TAB, ST_TAB_CROSSHAIR);
        assert(ST_OptionCount(image) == 1 + RETICLES + optional * CROSSES);
        for (int i = 0; i < RETICLES; ++i) {
            clickChoice(image, i + 1);
            assert(ppCrossPreview == 432 && !strcmp(crossPath, bgPPReticles[i].path));
        }
        clickChoice(image, 0);
        assert(!ppCrossPreview);
        click(ST_HIT_TAB, ST_TAB_HUD);
        assert(ST_OptionCount(font) == 1 + FONTS + optional * FILES);
        for (int i = 0; i < FONTS; ++i) {
            clickChoice(font, i + 1);
            assert(!strcmp(get("pp_font"), bgPPFonts[i].path));
        }
        clickChoice(font, 0);
    }

    // Save three imports. Restrict the next connection to built-ins and
    // reconnect to a game that allows the pack, without changing any cvars.
    clickChoice(font, FONTS + 1);
    click(ST_HIT_TAB, ST_TAB_CROSSHAIR);
    clickChoice(image, RETICLES + CROSSES);
    assert(!strcmp(crossPath, "pp/cross/diamond.tga"));
    click(ST_HIT_TAB, ST_TAB_SOUND);
    clickChoice(style, FIRST + TONES + 7);
    int before = writes;
    played = 0;
    for (int optional = 0; optional <= 1; ++optional) {
        connection = CA_DISCONNECTED;
        UI_Settings_Close();
        packPresent = optional;
        connection = CA_ACTIVE;
        UI_Settings_Open();
        click(ST_HIT_TAB, ST_TAB_SOUND);
        assert(!strcmp(ST_Shown(style), optional ? "18  beep 008" : "QC (sound unavailable)"));
        click(ST_HIT_TAB, ST_TAB_HUD);
        assert(!strcmp(ST_Shown(font), optional ? "font 001" : "Game (font unavailable)"));
        click(ST_HIT_TAB, ST_TAB_CROSSHAIR);
        assert(!strcmp(ST_Shown(image), optional ? "diamond" : "++ Diamond (fallback)"));
        assert(ppCrossPreview == 432 && !strcmp(crossPath, optional ? "pp/cross/diamond.tga" : "gfx/pp/diamond.tga"));
        assert(writes == before && !played);
        assert(!strcmp(get("cg_hitBeep"), "18") && !strcmp(get("pp_font"), "pp/fonts/font_001.ttf"));
        assert(!strcmp(get("pp_cross"), "pp/cross/diamond.tga"));
    }
    // A console selection while the menu is visible must refresh the preview.
    trap_Cvar_Set("pp_cross", "gfx/pp/dot.tga");
    ST_ReadAll();
    assert(!strcmp(crossPath, "gfx/pp/dot.tga") && !strcmp(ST_Shown(image), "++ Dot"));
    missingFile = "gfx/pp/dot.tga";
    PP_OpenPage();
    assert(!ppCrossPreview && !strcmp(ST_Shown(image), "Game (image unavailable)"));
    missingFile = "sound/feedback/pp/pulse.wav";
    trap_Cvar_Set("cg_hitBeep", "1035");
    click(ST_HIT_TAB, ST_TAB_SOUND);
    assert(!played && !strcmp(ST_Shown(style), "QC (sound unavailable)"));
    clickChoice(style, FIRST);
    assert(played == 1 && !strcmp(get("cg_hitBeep"), "1036"));
    missingFile = NULL;
    useDiamond = 0;
    assert(!openFile);
    puts("PASS connected ++ tones, reticles, fonts, previews, search, fallback and reconnect");
}

static void checkNavigation(void) {
    connection = CA_ACTIVE;
    overlay.window.flags = WINDOW_VISIBLE;
    UI_Home_Go(HM_NAV_SETTINGS);
    assert(destination == UIMENU_MAIN_OPTIONS);
    UI_Settings_Open();
    assert(settingsControl.window.flags & WINDOW_HASFOCUS);
    UI_PlusPlus_Open();
    assert(destination == UIMENU_MAIN_OPTIONS && st.tab == ST_TAB_PP);

    // Dismissing the selector must never click the Home button underneath.
    int page = findRow(ST_TAB_PP, "ui_ppPage");
    ST_OpenSelect(page);
    click(HM_HIT_NAV, HM_NAV_HOME);
    assert(st.select == -1 && destination == UIMENU_MAIN_OPTIONS);
    ST_OpenSelect(page);
    assert(UI_Settings_HandleKey(K_ESCAPE) && st.select == -1);
    click(HM_HIT_TAB, 0);
    assert(hfOpen == 0 && UI_Settings_HandleKey(K_ESCAPE) && hfOpen == -1);
    hfc.open = qtrue;
    assert(UI_Settings_HandleKey(K_ESCAPE) && !hfc.open);
    ST_OpenChooser(findRow(ST_TAB_TEAM, "cg_forceEnemyModel"));
    assert(UI_Settings_HandleKey(K_ESCAPE) && st.model == -1);
    assert(destination == UIMENU_MAIN_OPTIONS);
    // With no popup, the menu's onESC script runs settingsClose.
    assert(!UI_Settings_HandleKey(K_ESCAPE));
    UI_Settings_Close();
    assert(destination == UIMENU_INGAME);

    // Done must use the current connection even if the overlay is stale.
    overlay.window.flags = 0;
    connection = CA_DISCONNECTED;
    UI_Settings_Open();
    connection = CA_ACTIVE;
    click(ST_HIT_DONE, 0);
    assert(destination == UIMENU_INGAME);
    overlay.window.flags = WINDOW_VISIBLE;
    UI_Settings_Open();
    connection = CA_DISCONNECTED;
    click(ST_HIT_DONE, 0);
    assert(destination == UIMENU_MAIN);
    puts("PASS settings gear and ++ shortcut, popup dismissal, Escape to pause, Done after connection changes");
}

int main(void) {
    checkPages();
    checkSoundMenu();
    checkPreviewVolume();
    checkHud();
    checkCrosshair();
    checkTeam();
    checkConnectedMedia();
    checkNavigation();
    return 0;
}
