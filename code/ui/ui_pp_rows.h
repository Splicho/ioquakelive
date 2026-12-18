// SPDX-License-Identifier: GPL-2.0-or-later
// Standard Settings widgets. The active category is UI state, never a game profile.
#define P_HEAD(title) {ST_TAB_PP,title,NULL,ST_HEADING,0,0,0,NULL,0,NULL,-1,"ui_ppPage",P_PAGE},
#define P_ROW(title,var,kind,col,tip) {ST_TAB_PP,title,var,kind,0,0,0,NULL,0,tip,col,"ui_ppPage",P_PAGE},
#define P_FLAG(title,var,col) P_ROW(title,var,ST_BOOL,col,NULL)
#define P_RGB(title,var,col) P_ROW(title,var,ST_RGB,col,NULL)
#define P_RANGE(title,var,lo,hi,step,col) {ST_TAB_PP,title,var,ST_RANGE,lo,hi,step,NULL,0,NULL,col,"ui_ppPage",P_PAGE},
#define P_SELECT(title,var,opts,col,tip) {ST_TAB_PP,title,var,ST_SELECT,0,0,0,opts,ARRAY_LEN(opts),tip,col,"ui_ppPage",P_PAGE},
{ST_TAB_PP,"PlusPlus",NULL,ST_HEADING,0,0,0,NULL,0,NULL,-1},
{ST_TAB_PP,"Category","ui_ppPage",ST_SELECT,0,0,0,ppPages,ARRAY_LEN(ppPages),NULL,0},
{ST_TAB_PP,"Open ++ menu","ui_plusplus",ST_BIND,0,0,0,NULL,0,NULL,1},

#define P_PAGE "0"
P_HEAD("Frame pacing")
P_ROW("FPS cap","com_maxfps",ST_INPUT,0,"Enter 1 to 8000, or 0 for uncapped. Command rate stays independent.")
P_SELECT("Frame pacing","pp_pacing",ppPacingOpts,1,"Paced holds early frames. Grid only submits immediately. Late input starts work closer to presentation.")
P_ROW("Engine profiler","pp_profiler",ST_BOOL,0,"Writes frame timings to plusplus.log during live play.")
P_ROW("Find frame time, 1% and 0.1% lows under HUD > Draw FPS.",NULL,ST_TEXT,1,NULL)
P_HEAD("Optimizations")
P_FLAG("Cache movement","pp_predict",0)
P_FLAG("Batch mouse motion","pp_mouseBatch",1)
P_FLAG("Cache HUD","pp_hudCache",0)
P_FLAG("Reuse shadows","pp_shadowCache",1)
P_FLAG("Fast beam traces","pp_fastTrace",0)
P_FLAG("Defer Steam callbacks","pp_deferSteam",1)
P_FLAG("Reuse mesh poses","pp_meshCache",0)
P_ROW("Vector shading","pp_simd",ST_BOOL,1,"SSE2 shading on x86 Vulkan and OpenGL 1. OpenGL 2 uses GPU shaders.")
P_FLAG("Capture quick taps","pp_taps",0)
#undef P_PAGE
#define P_PAGE "1"
P_HEAD("Network")
P_RANGE("Time nudge (ms)","cl_timeNudge",-20,0,1,0)
P_FLAG("Auto nudge","cl_autoTimeNudge",1)
P_RANGE("Packet duplication","cl_packetdup",0,5,1,0)
P_SELECT("Local UDP port","pp_portCheck",ppPorts,1,"Off by default. Use only on an eligible connected IPv4 server.")
P_HEAD("Optional port comparison")
P_ROW("Measure only compares local ports to the current server without switching the game socket.",NULL,ST_TEXT,0,NULL)
P_ROW("Try and verify can interrupt play. The client restores the original port if it cannot confirm an improvement.",NULL,ST_TEXT,1,NULL)
#undef P_PAGE
#define P_PAGE "2"
P_HEAD("Enemy appearance")
P_SELECT("Material","pp_material",ppMaterials,0,NULL)
P_RANGE("Shading (%)","pp_shade",0,100,1,1)
P_FLAG("Separate colors","pp_parts",0)
P_RGB("Whole model","pp_modelColor",1)
P_RANGE("Outline width (0 = preset)","pp_outlineWidth",0,8,0.1f,0)
P_ROW("Defer player models","cg_deferPlayers",ST_BOOL,1,"Turn off to load the selected model immediately.")
P_HEAD("Hitbox display")
P_SELECT("Style","pp_box",ppBoxes,0,"Off by default. Depth tested and visual only.")
P_RGB("Color","pp_boxColor",1)
P_FLAG("Turn with player","pp_boxTurn",0)
P_RANGE("Line width","pp_boxLine",0.1f,5,0.1f,1)
P_RANGE("Opacity (%)","pp_boxAlpha",0,100,5,0)
P_RANGE("Width (%)","pp_boxWidth",25,200,5,1)
P_RANGE("Height (%)","pp_boxHeight",25,200,5,0)
#undef P_PAGE
#define P_PAGE "3"
P_HEAD("Map")
P_FLAG("Solid walls","pp_map",0)
P_RGB("Wall color","pp_wallColor",1)
P_ROW("Sky color","r_fastSkyColor",ST_RGB,1,"Requires Disable Skybox in Video settings.")
P_FLAG("Custom fog","pp_fog",0)
P_RGB("Fog color","pp_fogColor",1)
P_RANGE("Fog density","pp_fogDensity",1,100,1,0)
P_SELECT("Apply map changes","ui_ppReload",ppRefresh,1,"Reloads the level materials and lighting with vid_restart.")
P_HEAD("Lightning beam")
P_SELECT("Beam","pp_beam",ppBeams,0,NULL)
P_RGB("Beam color","pp_beamColor",1)
P_RANGE("Beam width","pp_beamWidth",0.1f,16,0.1f,0)
P_RANGE("Opacity (%)","pp_beamOpacity",0,100,1,1)
P_FLAG("Hide other beams","pp_hideBeams",0)
P_FLAG("Hide player LG","pp_hideLG",1)
#undef P_PAGE
#undef P_HEAD
#undef P_ROW
#undef P_FLAG
#undef P_RANGE
#undef P_RGB
#undef P_SELECT
