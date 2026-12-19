# WolfcamQL `.fx` Scripting Port - Implementation Notes

Last updated: 2026-11-21
Repository: `C:\Users\stupi\Documents\Repos\openql`
Reference tree: `C:\Users\stupi\Documents\Repos\wolfcamql-master`

This document describes what was ported, where it lives, what is verified, what is broken, and what a follow-up agent should do next. It intentionally documents approximations and failures. Do not assume "it compiles" means "it works."

---

## 0. Post-handoff update (latest)

A later round of changes (by ChatGPT, then reviewed/staged here) supersedes parts of sections 1, 9, and 10 below:

- The full FX local-entity lifecycle was ported:
  - nested `distance` / `impact` evaluation
  - motion / gravity / bounce / trace handling
  - model axes and lifetime
  - light handling
  - fade/scale updates
- The JIT/token cache was replaced:
  - the huge offset-indexed `jitToken[...]` array is gone
  - a bounded 4096-bucket hash table is used
  - token strings are owned by the cache
  - `CG_FreeFxJitTokens()` walks bucket chains
- Regression tests were added under `tests/`:
  - rail, fade, motion, nested distance, impact, model axes, lifetime, light
  - both interpreted and `--compiled` cache paths pass
  - reported CPU check: roughly 23.7 ms/update interpreted vs 7.3 ms/update compiled for 10,240 rings (mock renderer)
- Rail and gib rendering issues were reported fixed after these changes.
- Gore and q3mme assets were folded into `pak01.pk3`; separate `pak-gore`,
  `pak-fx`, and `pak-fx-assets` paks were removed to avoid pure-server checksum
  kicks.
- Latest staged cgame: **1,483,776 bytes**. Verify staging again before testing.
- FX logging was reduced:
  - `cg_fxDebug 0` is the default
  - per-submitted-ref-entity logging is now level **4**, not 3
  - `fxdebug.log` has a hard **8 MB** cap
  - the previous 190 MB debug log was deleted
- Set `cg_fxDebug 0` for normal play. Level 3 is diagnostic; level 4 is extremely verbose.

If the reader needs the original failure analysis, sections 9-10 are retained below as historical context.

---

## Water caustics, r_caustics (FX-37)

`r_caustics` 0 off (default), 1 always, 2 only while a demo plays. Rippling
light on what is under water, and thrown back onto the walls just above it.
Code: `code/renderergl2/tr_caustics.c`, `glsl/caustics_vp.glsl`,
`glsl/caustics_fp.glsl`.

**Where the water is.** `R_CausticsWorld` (called by `RE_LoadWorldMap`) reads
the water brushes of the BSP: water contents, not lava or slime, boxes from
the six axial sides. Each box keeps:

- the height of the real surface over it: a box whose top is the bottom of
  another water box takes that box's surface, and is not "exposed";
- a tint: the most colourful stage texture of the visible water shader on its
  sides, at full brightness, then halfway back to white.

`r_causticsDebug 1` lists the boxes at map load.

**How it is drawn: a lit pass, not a screen-space one.** Between the last
opaque surface and the first blended one of the main view
(`RB_RenderSurfsWithCaustics` in `tr_backend.c`), `RB_CausticsPass` picks the
opaque surfaces whose box reaches one of the 16 nearest water boxes in the
frustum, and draws them again with the caustic program:

- depth tested `LEQUAL` against what is there, with polygon offset (as the
  SSR material pass), no depth write, alpha untouched;
- blended `dst * (caustic + 1 - mean)`: the lines brighten, the gaps darken
  by as much on average, so the surface keeps its brightness.

Why this and not a screen-space pass over depth plus the water mask:

- **Fairness.** Only pixels already on screen change, so nothing hidden can
  show. A player under water gets caustics as light on its visible pixels.
- **Order.** The pass sits under the water surface, decals, smoke and
  sprites. A screen-space pass would add light over sprites in front of the
  water.
- **Depth.** Where the water writes depth, the depth buffer holds the water
  surface, not the floor.
- **MSAA.** It resolves like any other surface.
- **Exact inputs.** World position and normal come from the vertices, and
  the surface's lightmap is at hand for the shadow test.

The cost is one more draw for each surface near water, and nothing when no
water box is in view.

**Which surfaces.** Faces and triangle soups now carry their box in
`srfBspSurface_t.cullBounds`, copied at load; before, only patches filled
it. Edge-chip surfaces carry one too. Models use their origin plus the frame
radius. In the band above the water, a flat face counts only if it can catch
reflected light: not a floor, and turned towards the water or hanging over
it. Alpha-tested shaders are skipped, because the pass has no alpha test.

**The pattern.**

- `R_CreateCausticsImage` builds `*caustics` at start: a 256² tileable net
  made from the borders of a Voronoi diagram (6×6 jittered cells on a torus,
  the lookup warped by whole-period sines). Brightness is
  `exp(-(F2-F1)·6/0.16)`.
- The shader samples two layers drifting apart, combined with `min()`. Each
  layer gets three taps for a colour fringe, which widens with depth.
- Under water, the net is projected from the water plane along a refracted
  light that drifts sideways with depth and towards walls, so the net runs
  down walls stretched rather than in streaks. Models (lit by the light
  grid) keep only the common drift: their normals turn within a few units,
  and the drift towards the normal squeezed the net into thin stripes
  across a player's legs and arms.
- Above water, it becomes softer horizontal bands up to `r_causticsAbove`.
- **Weights.** Strength falls off as `exp(-depth / r_causticsDepth)`,
  ramps in over the first few units under the surface, and fades out over
  the second half of `r_causticsDistance` and under fog. Floors get full
  strength, walls about half, ceilings little.
- **Shadow proxy.** The luminance of the lightmap gates the effect
  (`smoothstep(0.04, 0.22)`). Surfaces without a lightmap use the vertex
  light, and models use the light grid. `r_causticsShadow` sets how strong
  the gate is.

**Cvars.** `r_causticsIntensity` 1, `r_causticsScale` 160 (tile size in
units), `r_causticsSpeed` 1, `r_causticsDepth` 384, `r_causticsAbove` 48,
`r_causticsDistance` 1536, `r_causticsShadow` 1. Debug: `r_causticsDebug` 2
shows the masks (red under water, green above, blue shadow test, black drawn
with no caustic), 3 lists the surfaces the boxes reach for one frame;
`r_causticsProfile N` prints the GPU time of the pass.

## Liquid gore (FX-17)

`cg_goreQuality 1` (default, for play) or `2` (video capture) with `cg_gore >= 1`
turns the blood of cg_gore into a liquid drawn by renderergl2 (`r_fluidCaps 1`):
drops and lumps simulated in `cg_gorefluid.c`, screen-space fluid surfaces,
one lit stain layer for every stain, run and pool (`cg_gorestain.c`), mist and
dye as volumes (`tr_fluid.c`). `0` keeps the FX-16 sprites and decals; since
FX-27 its stains go to the renderer's stain layer too (`cg_goreStainLayer`, below),
and its flying drops and mist multiply what is behind them like the stains do
(`gore/drop`, `gore/mist`: absorption textures, `GL_ZERO GL_ONE_MINUS_SRC_COLOR`),
so they are as dark as the place they fly through instead of lit by the light grid.

Cost controls (archived; a budget of 0 follows cg_goreQuality):

| cvar | default | meaning |
|---|---|---|
| `cg_goreMaxDrops` | 0 (600 at q1, 1200 at q2) | drops and lumps simulated at once; over it up to 32 a frame of the farthest from the camera shrink away (0.5 s) for nearer new ones, and any other new drop only leaves its stain |
| `cg_goreMaxStains` | 0 (1024 at q1, 1536 at q2; at most 1638) | stains in the stain layer; past 3/4 of it the oldest start their 5 s fade, and far past it a new stain is not made |
| `cg_goreMarkTime` | 0 (cg_impactMarkTime) | stain life in ms, never under 15 s with liquid gore (the last 5 s it thins out, edges first, and dries) |
| `cg_goreDropLife` | 1 | scale of how long a stuck drop or lump stays (up to 4) |
| `cg_goreAmount` | 1 | how much blood, 0.25 .. 2: fewer and bigger drops below 1, bigger above |
| `cg_goreLodNear` | 600 | up to here (units) every drop is simulated |
| `cg_goreLodFar` | 1600 | up to here half the drops (each with the blood of two) and half the mist; beyond, out of the PVS or outside the view cone (past 160 units) no drop is simulated, only its stain is left where its arc lands, and no mist. New mist also stops while a frame already has 48 puffs (96 at q2) |
| `cg_goreStainLayer` | 1 | FX-27: at `cg_goreQuality 0`, when the renderer keeps a stain layer (`r_fluidCaps 3`), the stains go there instead of being polygons: overlapping stains merge (the largest of them, `GL_MAX`) and are shaded matte, the scene multiplied by what the blood lets through, so an overlap does not darken twice. 0: the FX-25 polygon stains (also what opengl1 and other renderers get) |
| `cg_goreStats` | 0 (not saved) | 1: CPU time of the gore simulation, stains and bursts once a second; 2: every frame; 3: also the live stains by kind (splats, trail stretches, runs, beads) and splat size every frame |
| `r_fluidStats` | 0 (not saved) | 1: GPU time of the copy, stain (layer + shading), drop and mist passes once a second (average and worst); 2: every frame |
| `r_fluidSkip` | 0 (not saved) | debug: 1 no stains, 2 no drops, 4 no mist, 8 stain gloss shaded to the last drop (as before FX-27, for A/B images) |

### The persistent stain table (FX-25, FX-27)

The renderer keeps the stain layer from frame to frame; the cgame only sends
what changed. `r_fluidCaps` says what the renderer can do: bit 1 takes
`RT_FLUID` (drops, mist, stains), bit 2 keeps the stains; renderergl2 sets 3,
other renderers 0 (the cgame then draws the FX-16/FX-25 polygons and sprites).

- **The table.** 2048 slots (`FLUID_MAX_WET`), one per stain, the same index as
  the cgame's `gs.wets[]` (`cg_gorestain.c`). A row is 5 RGBA float texels
  (`R_FluidAddEntity`, `fluid_wet_vp`): centre + dryness, u half extent + uv
  offset, v half extent + uv offset, normal + wetness, uv scale + thickness +
  a code (0 a stain, `1 + drain` a run draining from the top, `-(1 + drain)` a
  wall splat draining into its runs, 0.5 a trail stretch). The shape is the
  stain shader's first image (its mask).
- **Messages** (`refEntity_t`, `reType RT_FLUID`). `frame FLUID_WET`, `skinNum`
  the slot: thickness 0 (or no shader) frees the slot, anything else
  (re)writes the row; the row is marked dirty. `frame FLUID_WET_SCENE` once a
  scene: draw the table in this scene; `oldframe 1` first forgets it all. The
  cgame sends that clear when it is out of step: a demo seek (time going
  back), a new cgame or renderer (`CG_GoreStainRegister`), or stains coming
  back on after `cg_addMarks 0` / liquid gore off.
- **When the cgame sends a stain** (`CG_GoreDrawWets`): when new; every frame
  while it grows, crawls (runs), drains or fades; a trail stretch whenever it
  has grown; once settled (`CG_GoreWetSettle`: grown, crawled and drained)
  only when the refresh sweep passes its slot (`WET_REFRESH`, all 2048 slots
  every 100 ms) and its bytes (thickness, dryness, wetness, drain) changed;
  when it expires, as freed. A paused demo sends nothing.
- **Renderer side** (`tr_fluid.c`). `Fluid_WetSync`: when shapes came, went or
  changed, the live slots are grouped by mask (a counting sort, at most 32
  shapes) into an order texture; dirty rows go up in runs (gaps of up to 8
  clean rows sent along), or the whole table after a clear. `Fluid_WetPass`
  culls the rows to the view frustum for the scissor box and the light
  bounds. `Fluid_DrawWet`: one instanced-like draw per shape (6 vertices a
  stain, the vertex shader reads its row), each stain a deferred decal over
  the depth copy writing thickness, wetness and dryness into the stain layer
  with `GL_MAX`, so overlapping stains are one pool; then one full-screen
  pass shades the layer over the scene (`fluid_stain_fp`). A stain under
  about 1.5 pixels across is dropped in the vertex shader.
- **Budget.** `cg_goreMaxStains` (1024 at q1, 1536 at q2, at most 1638 with
  what is fading); past 3/4 of it up to 8 a frame start their 5 s fade, the
  smallest of the oldest 48 first (trail dots and spatter before big pools).
- **FX-27 cost.** The settled scene (`work/FX-27/tools/idle.py`: 5 bursts on a
  floor, 25 s later, 1440p, RTX 4070) went from 0.74-0.77 ms to 0.40-0.53 ms
  GPU: a stain whose gloss is under 3% is shaded by its colour alone (the
  relief, light grid, dynamic lights, cube map and screen-space reflection
  run only where it is still wet; this was most of the shading time once the
  stains live their whole life), and a blob running down a wall leaves one
  stain a stretch (`CG_GoreTrail`: a band as wide as the blob, round at both
  ends, that grows with it; a new stretch past 40 units, a bend, another wall
  or a thinner blob) instead of a splat every few units (hundreds a burst on a
  wall). What is left is the layer itself: the pixels of big overlapping
  floor pools.

## Wet surfaces, r_wetness (FX-42)

`r_wetness 1` (or `2`, demos only; default 0, latched: it builds the code
into lightall at renderer start) in renderergl2. Blood stains and pools and
the splashes of water make the surfaces under them wet: smoother, a little
more reflective and a little darker where they are porous, so the cube maps
(`r_cubeMapping`) and the screen space reflections (`r_ssr`) show a wet
sheen on them.

- **The mask.** A screen space mask (`_fluidWetness`, RGBA8, full
  resolution), drawn right after the depth prepass and before the main pass
  (`RB_WetnessPass`, tr_fluid.c): r how wet, g how much of it is blood that
  shades its own sheen in the stain composite. Every stain of the kept stain
  table (FX-25) is projected on the prepass depth as a deferred decal, the
  same draw as the stain layer (`fluid_wet_vp/fp` with `WETNESS_MASK`), a
  fifth larger for a damp halo past the blood; the wet patches of water
  splashes are discs drawn the same way (`WATER_PATCH`). `GL_MAX` keeps the
  wettest.
- **Why screen space, not decal space.** Decal space would have every lit
  fragment walk the stains near it (hundreds, through a grid rebuilt every
  frame). The mask is one texture read per fragment plus one quad per
  visible stain, and it follows whatever the blood lies on (floors, walls,
  curves, brush models). A surface in front of a wet one is not wet by
  mistake (each decal tests the depth against its plane, 2.5 units); a
  translucent surface over a wet floor is never wet (only opaque stages
  read the mask).
- **lightall** (`USE_WETNESS`, only when r_wetness was on at start): reads
  r at gl_FragCoord (as the ambient occlusion), flattens the normal map
  towards the vertex normal (the film fills the relief), darkens the albedo
  by up to 8% (smooth) to 32% (rough, porous), lowers the roughness to 0.06
  and raises F0 by 35% (at least 0.04). Following Lagarde's wet surface
  model. The fast path (no normal or specular mapping) only darkens, by up
  to 20%: it has no specular to sharpen. Dynamic lights get the wet
  roughness too.
- **r_ssr.** The material pass reads the same mask: the cube map term it
  hands the reflection pass uses the wet roughness and F0, as lightall does,
  and its own roughness and F0 become a water film's where it is wet and not
  blood with its own sheen (g). With wet surfaces on screen, every opaque
  world surface may go into the material pass (`R_SsrMaterialParams`, x -1):
  it reflects only where it is wet (dry pixels discard).
- **Drying** (`CG_GoreSurfaceWetness`, cg_gorestain.c). Each stain sends how
  wet it leaves the surface (a sixth texel of its row, `shaderRGBA[2]`): a
  pool on a floor 1, a splat on a wall 0.75, a bead 0.8, a run or a trail
  0.6, times a dry-out over its life: soaked for the first 10%, dry at 70%,
  then the final fade. So it follows `cg_goreMarkTime` (or
  `cg_impactMarkTime`). In 64 steps, so a settled stain is sent again only
  when its byte changes (the refresh sweep). A stain in water leaves nothing
  (under water all is wet already; the FX-32 dye and underwater look stay as
  they are).
- **Water splashes** (cg_wetness.c). A player jumping into or out of the
  water (EV_WATER_TOUCH, EV_WATER_LEAVE: strength 0.6, 0.45) and a missile
  or bullet hit in the water or up to 64 units over it (rocket, grenade,
  BFG 1, prox 0.6, plasma 0.45, the rest 0.2) throw 5 to 16 throws out of
  the water surface (found by halving along the vertical): a straight line
  out, then down to where it lands. Where it lands above the water, not on
  sky or what takes no marks, a wet patch (6 to 22 units across times the
  strength) stays 1.5 to 7 s and dries from the edge in; on a floor it is
  wetter than on a wall. At most 6 splashes a frame, 64 patches; they are
  sent every frame (`RT_FLUID`, `FLUID_WATER_WET`).
- **Cost.** The mask needs the prepass depth: with nothing else asking for a
  prepass, it is drawn only in frames with something wet in the scene
  (`R_WetnessWanted`), so a map without blood or splashes pays nothing. It
  forces the render FBO (`R_ScenePassWanted`) like the other effects. With
  r_wetness 0 nothing changes: the shaders are the same and no mask or
  patch is made. Perf: `.work/FX-42/serve/perf.md`.

| cvar | default | meaning |
|---|---|---|
| `r_wetness` | 0 | 0 off, 1 always, 2 demos only (latched) |
| `r_wetnessStrength` | 1 | scales the mask, 0..2; 0 renders as if dry (A/B in one frame) |
| `r_wetnessDebug` | 0 (not saved) | 1 the mask over the scene (cyan how wet, red where the blood shades its own sheen), 2 prints what the pass got once a second, 3 both |
| `wetsplash [strength]` | command | a test splash where the view meets the water (or up to 64 units over it); prints how many patches it left |

## Temporal anti-aliasing, r_taa (FX-36)

`r_taa 1` (or `2`, demos only) in renderergl2, `code/renderergl2/tr_taa.c`,
shaders `glsl/taa_*.glsl` (full screen passes) and `glsl/taavelocity_*.glsl`
(entity motion). Cvars: `r_taaFeedback` (0.9), `r_taaSharpen` (0.45; Titan tuning, EV FX-36),
`r_taaDebug` (1 motion, 2 pixel kind and depth, 3 print history resets).

**Jitter.** Only the first scene of a frame that has the world in it is
jittered (`R_TaaBeginScene` from `RE_RenderScene`, `R_TaaJitterView` right
after `R_SetupProjection` in `R_RenderView`): Halton (2,3), 8 phases, added to
`projectionMatrix[8]` and `[9]` of that view only. Portals, mirrors, cube map
faces, shadow views, `RDF_NOWORLDMODEL` scenes (the HUD's 3D models) and 2D
are never jittered. The view weapon is jittered with the view (it shares its
projection) and is anti-aliased with it.

**Motion buffer** (`RB_TaaMotion`, end of the main view in `RB_DrawSurfs`,
after the opaque, translucent, smoke, gore, soft sprites and flares are in
the depth): RGBA16F, full size, two of them (this frame and the one before).

| channel | content |
|---|---|
| rg | motion in viewport uv: position now minus position in the frame before, both without the jitter |
| b | kind: 0 world, 0.5 entity, 1 view weapon (`RF_DEPTHHACK`) |
| a | view distance (world units, along the view axis) |

1. Camera pass (full screen): the depth taken back to the world with this
   frame's jittered view-projection and projected with the frame before's
   unjittered one. It is exact for the world.
2. Entity pass: the opaque `RT_MODEL` surfaces of the view drawn again with
   `backEnd.velocityFill` (like the SSR material pass), depth tested against
   the scene's depth (LEQUAL plus a polygon offset; with MSAA the depth is
   resolved first). Each vertex goes through the jittered MVP (same pixels as
   the scene), the unjittered MVP, and the frame before's camera times the
   entity's matrix then. Depth hack keeps its 0..0.3 range, so the weapon
   lands on its own pixels.
   * The renderer gets no entity numbers, so the front end finds each entity
     in the frame before: same model, skin, shader and first or third person
     flags, the nearest one within `64 + 3 * dt_ms + camera move` units.
   * MD3 vertex animation: the pose before is rebuilt from the two frames
     bound now (same frames: the old lerp; one frame on: the old frame;
     another animation: the current pose).
   * IQM skeletal models: no pose of the frame before; the skeleton moves
     rigidly with the entity's matrix. Limitation, see below.

**Resolve** (`RB_Taa`, `RB_PostProcess`): after reflections, smoke, sun
shafts, lava smoke and haze, before the tone mapping. So auto exposure, tone
map, water refraction, shock waves, heat haze, bokeh/blur, DOF and film all
get the resolved image, and film grain never enters the history. Soft
sprites, smoke, gore and the AO/SSAO are already in the scene. Bloom (QL post)
runs later on the display image. The HUD and 2D are drawn after the post
process.

* 3x3 neighbourhood of the new frame in YCoCg, colours compressed by
  `c / (1 + max(c))` (HDR safe), variance clip (gamma 1, 0.75 on the weapon,
  0.5 where uncovered) also bounded by min/max, clipped towards the box
  centre.
* Motion taken from the nearest pixel of the 3x3 (dilation: edges move with
  what is in front).
* History fetched with a 5-tap Catmull-Rom.
* Disocclusion: none of the 3x3 of the frame before's motion buffer around
  the reprojected spot agrees in depth (within 10% + camera move + 8 units)
  and in "is the weapon": history weight drops to 0.25.  The 3x3 matters:
  the jitter moves every silhouette by up to a pixel a frame, so testing the
  one pixel took every outline for uncovered and left players, the weapon
  and object edges as aliased as with no AA (found on Titan, EV-36).
* Feedback `r_taaFeedback`, 0.75 at most on the weapon (it sways on its own),
  down 20% at 40 px/frame of motion, 0 when off screen or reset.
* Sharpen (5 taps, clamped to the neighbours so no halos) from the history
  into the scene; the history itself stays unsharpened.

**History resets**: seek (time goes back or jumps more than 1 s), new map,
camera jump (faster than 4000 u/s and more than 64 units: teleport, respawn,
follow another player), view size change, r_taa off, vid_restart (targets
and programs rebuilt). The demo seek prewarm (`RDF_SIMULATE`) draws nothing
and does not touch it; the prewarm frames that are drawn rebuild it.

**Capture**: works with `video` (CAP-05 readback reads the final image after
2D, unaffected). With timescale slow motion each drawn frame is a new jitter
phase and the motion is small: it converges better than at normal speed.

**Motion blur later**: `R_TaaMotionTexture()` returns this frame's motion
buffer (0 if no anti-aliased view this frame), valid from the end of the main
view's `RB_DrawSurfs` until the swap. A motion blur pass would go after
`RB_Taa` in `RB_PostProcess`, sample along `-rg * viewport size` (scaled by
shutter / frame time), use `a` for the depth-aware tile max / neighbour max
(McGuire 2012), and treat `b == 1` (weapon) separately (no blur, or its own).
The buffer is produced whenever `r_taa` is on; a motion blur without TAA would
call `RB_TaaMotion` for the view without jittering (`taaJitter` 0).

**Limitations**
* IQM skeletal animation: rigid motion only (no previous bone matrices).
* Alpha-tested holes in opaque entities take the entity's motion; GPU
  deformVertexes on entities are not replayed in the motion pass.
* Translucent things (sprites, beams, particles, smoke) have no motion of
  their own: they take what is behind them; the clip keeps them from
  trailing, at the cost of a little shimmer.
* Portals and mirrors are drawn unjittered and reprojected with the main
  camera: their content is clipped hard, not anti-aliased.
* Entities are matched by model and distance: two identical models crossing
  in one frame can swap (one frame of wrong motion, clipped).

## Volumetric light of the dynamic lights, r_dlightVolumetric (FX-35)

`r_dlightVolumetric` 0 off (default: nothing allocated, no pass), 1 always, 2 only while a demo plays. The light
of the strongest dynamic lights in view (rockets, plasma, BFG, cg_lightFx explosions and impacts) scattered by
the air towards the eye: a halo around each, cut by whatever is in front of it. Code:
`code/renderergl2/tr_dlightvol.c`, `glsl/dlightvol_vp.glsl`, `glsl/dlightvol_fp.glsl`; called from
`RB_PostProcess` after the sun shafts, before the lava smoke and the distance haze.

- Per pixel, half resolution: the single-scattering integral of each light along the view ray up to the scene
  depth, in closed form (one atan2 per light), falloff `r^2 (1/(d^2+c^2) - 1/(r^2+c^2))` like the renderer's
  dynamic lights, a soft core `c = 0.12 r`. Joint bilateral upsample against the full resolution depth; added
  before the tone map with r_hdr, screened (never past white) in an 8-bit scene.
- Occlusion without shadow maps: the scatter pass's vertex shader tests 13 depth taps on a disc around each
  light's projected centre; a hidden light fades out, so do lights off the screen and the viewer's own
  (within 40-140 units of the eye).
- **Shafts with r_dlightShadows (FX-34).** A light with a cube in FX-34's atlas this scene takes a 16-sample
  equi-angular march (jittered per pixel and frame) that looks each sample of air up with FX-34's
  `DlightShadow()` (dshadow_common.glsl, prepended under USE_DSHADOW via `GLSL_DlightShadowDefines`). Such a
  light skips the occlusion test and the screen-edge fade. FX-34's lookup reads one light from
  `uniform vec4 u_DShadowInfo0`; this pass draws up to eight lights at once, so in its shadowed variant that
  declaration becomes a plain global filled per light from `u_DlightShadow[]`, and
  `RB_DlightShadowUniforms()` fills each element through a stand-in shaderProgram_t. One bilinear shadow tap
  per sample with `r_dlightShadowsBias`. Units: 7 scene depth, 8 the half resolution glow, 13 (DSHADOW_TMU) the
  atlas as sampler2DShadow in the shadowed scatter program only.
- **Strength (recalibrated on Titan, 2026-12-19).** `r_dlightVolumetricStrength` default **0.5** (was 1), and a
  light's glow grows with its radius squared only up to a rocket's light (radius 200); past it, with the square
  root of the radius (`DV_Intensity`, `DV_KNEE_RADIUS`). Why: at the delivered 1.0, under the cinematic preset
  (r_hdr, auto exposure in dark maps, r_depthHaze), every explosion within about 300 units became a white blob
  that hid the players and walls; a flat 0.25 fixed that but left rockets and plasma almost invisible in the
  8-bit live scene. With the knee, rockets and plasma glow at 0.5 and explosions (radius 330-355) at about 0.22,
  BFG impacts (450) at about 0.15, the values the sweeps found natural in both looks. The range stays 0 to 4.
- Other cvars: `r_dlightVolumetricMax` 4 (1-8 lights), `r_dlightVolumetricDebug` (1 glow alone, 2 every light
  through the march with no shadows, 3 list lights), `r_dlightVolumetricProfile` (GPU timer),
  `r_dlightVolumetricTest` (N synthetic lights for measuring).
- Cost on Titan (RTX 4070), 1440p: closed form 0.06 / 0.08 / 0.10 ms for 1 / 4 / 8 lights in the live look,
  0.10-0.14 ms in the cine preset; the shadow march 0.14-0.27 ms. Details: the ticket's Outcome.
- Left out: smoke density (tr_smoke.c's volume is private), extinction along the ray, a temporal filter for the
  march.

## Contact shadows, r_contactShadows (FX-38)

`r_contactShadows 1` (or `2`, demos only; latched) in renderergl2,
`code/renderergl2/tr_contactshadow.c`, shader `glsl/contactshadow_fp.glsl`
(vertex shader shared with the AO, `ao_vp.glsl`).

**Where.** Main view only, right after the depth prepass, next to the AO.
The prepass is drawn in two parts when the pass will run
(`backEnd.prepassPart`): the world, brush models and the view weapon first,
then a depth copy (`_csWorldDepth`), then the other models. A pixel is a
model where the full depth is in front of the world's.

**March** (half resolution by default, one pixel of each 2x2, rotating with
r_taa): view position and a normal from the depth; faces turned from the light
get nothing; `r_contactShadowSteps` steps over `r_contactShadowLength` units
toward the light, jittered with interleaved gradient noise (fixed on screen
without TAA, golden-ratio shift per frame with it). A step behind the depth
there by more than a bias and less than `r_contactShadowThickness` is shadow,
softened toward the end of the ray and toward the thickness. The world only
casts on models (its shadows on itself are in the lightmap); models cast on
everything. Then a depth-aware 2x2 bilinear (3x3 at full res) upsample to
an R8 visibility with the strength in it, read by the main pass on `CS_TMU`
(11; 13 is the dynamic light shadow atlas).

**Light.** Sun direction when the map has one (`tr.sunLight`) and the light
grid at the eye points at it (tr_bsp.c's 0.75 test, blended); else the
grid's dominant direction at the eye. Clamped to at least 0.35 up. Weight =
how directed the grid light is there (ambient clamped like entity lighting).
Eased over 0.2 s, reset on cuts. Only the viewer's position is used.

**Combining** (no double darkening): lightall multiplies the directed
share only (light grid directed light, the 75% directed split of the
lightmap, the r_sunlightMode sun); with r_sunShadows and contact shadows
marched toward the sun, the contact shadow is folded into the screen shadow
mask as `min()` where the mask is lit and stays on the baked direct share
where it is dark (per pixel: `contact = mix(c, 1, mask)`), marched toward
the light grid it is never folded in (`u_ContactShadowParams.w`); with r_ao
the directed share gets `min(ao, contact)`; generic / vertex-lit stages
(r_vertexLight) get `0.25*ao + 0.75*min(ao, contact)`; r_playerShadows and
the `markShadow` blob add only the darkness beyond what the contact shadow
gave: they take back `mix(1, c', 0.75)` with `c' = min(ao, c) / ao` when
r_ao ran (they read the AO result too), and nothing over lightall receivers
in a view whose contact shadows went into the sun mask (Titan, FX-38
integration: taking back the full share there made the floor brighter with
the effect on). Dynamic lights and the view weapon never get it. Fullbright
skins (the cine preset's `keel/bright` enemies) take no light, so no
contact shadow either.

## Lens flares and lens dirt (FX-40)

`r_lensFlare` 0/1/2 (2 = demos only), `r_lensFlareStrength`, `r_lensDirt` (strength, 0 = off), plus
`r_lensFlareThreshold`, `r_lensFlareSun`, `r_lensFlareDebug` (cheat) and `r_lensFlareProfile` (GPU ms).
`code/renderergl2/tr_lensflare.c`, `glsl/lensflare_{vp,fp}.glsl` (one fragment file, one `PASS_*` define per
pass), one call in `RB_PostProcess` right after `RB_Taa`. All off by default; off, nothing is allocated and
`RB_LensFlare` returns on its first line. Setting either cvar makes the scene render target at the next
renderer start (`R_LensFlareWanted` in `R_ScenePassWanted`), so it takes a vid_restart.

**Why not QL's bloom.** `RB_Bloom` (tr_qlpost.c) runs after the whole post process (tone map, DOF, film) on the
graded 8-bit image (`r_enableBloom 1` by default, active under the cine preset; no scene FBO at all in a clean
config). Its bright pass cannot feed a pre-tonemap composite, so the lens keeps its own chain, built the same
way: bright pass at 1/4 (scene x the exposure the tone map is about to apply, soft threshold), halved to 1/64, a 32x18
"energy" image (every 1/64 texel under a wide Cauchy kernel; alpha = mean brightness of the screen), the ghosts
at 1/4 (five ghosts scaled through the centre, coating tints, slight per-channel scale; all from the 1/16 image
through a four-tap rotated-grid defocus kernel, 0.9 texel for the small ones and 1.6 for the two large ones, so
they are soft blobs and not copies of a lit wall's relief, which the small ones were when read from 1/8 on Titan
with HD textures (1/32 made small lights blocky); a halo ring from 1/32; a soft glare from 1/8), then one full-res additive composite into the
scene FBO divided by the exposure. A screen bright all over dims ghosts (1/(1+20 mean)) and dirt
(1/(1+3 mean)) so a blast filling the view does not copy itself in coloured slabs. The lens goes in after TAA
has stored its history, so it never enters it.

**Exposure and threshold (Titan, FX-40 outcome).** The bright pass thresholds what will be on screen, so it needs
the exposure the tone map applies; the composite divides it back out. With `r_toneMap` that exposure is not
known on the CPU: `tonemap_fp.glsl` multiplies `2^(r_cameraExposure - autoExposure)` by the average level it
reads from `tr.calcLevelsImage` (`r_autoExposure`, adapting over ~1 s) or `tr.fixedLevelsImage` (a fixed -1,
which halves it). The lens reads the same image (unit 8, shared with the halo, which those passes do not read)
and works it out the same way (`toneExposure` in lensflare_fp.glsl), divided by the white level, so 1 is white
in every preset. The delivered code assumed `2^(r_cameraExposure - 1)` = 1 under the cine preset (real: ~0.78
on cliffside, 0.06 to 1 by the auto exposure range) and 2 with fixed levels (real: 1). Automatic threshold:
0.9 in LDR; 1.5 with r_hdr alone (r_cameraExposure 1 is a stop over: cliffside's sky ~1.2, blasts 1.5-2); 0.7
with r_hdr + r_toneMap, where the filmic curve reaches white at 1: under the cine preset cliffside's sky sits
at ~0.45 (0.6 at the darkest auto exposure), floor lit by a blast 0.5-0.6, blast cores 0.6-0.8+. With the
delivered 1.5 the cine preset got no flares from rocket blasts at all, only from the map's sun.

**The sun.** Quake 3 skies do not draw the sun: q3map_sun is a direction (cliffside's sky box peaks at 0.69, its
`q3adm02_skyflare` sprites at ~0.2). The bright pass adds the map's sun (`tr.sunLight`, `refdef.sunDir`) as a
disc 6x white where the sky shows (depth 1.0, so walls and players hide it pixel by pixel); the composite draws
its core and glow and lets it light the dirt around it. Only when a sky was drawn this view
(`backEnd.skyRenderedThisView`), so nothing with `r_fastsky 1` (the clean config's default).

**The dirt** is generated at first use from a fixed seed (768x432 RGBA8, value-noise film, 14 smudges and wipe
marks, ~830 dust specks of many sizes, the big ones out of focus with a rim); no image file. It is lit by
`1 - exp(-gain * energy)` plus the sun term, so it shows only while something bright is in view, in that light's
colour.

Everything is private (own programs, VAO, RGBA16F targets outside `tr.fbos`, texture units 7-12), like
tr_sunshafts.c. Needs GL 3.2 and FBOs, no compute. Perf and evidence: FX-40 delivery (perf.md,
EVIDENCE-HINTS.md).

## Weapon effects (FX-52)

`code/cgame/cg_weaponfx.c`, shaders in `scripts/ioql_weaponfx.shader`, sprites
from `code/tools/gen_weaponfx_textures.py` (`gfx/misc/wfx_atlas.png`,
`wfx_glow.png`, `wfx_energy.png`). Optional,
cosmetic looks for the weapons the style cvars of FX-45/46/47 (lightning, rail,
plasma) do not cover. Nothing hides a player.

| cvar | default | what |
|---|---|---|
| `cg_gauntletStyle` | 0 | 0 stock blade, 1 Plasma Saw (energy disc with hooked teeth, blurred copies while it spins fast, afterimages behind a moving third person gauntlet), 2 Arc Disc (blue charge, three or four arcs crawling round the rim every 35 ms, crackle sparks off it), 3 Inferno (blade glowing like a coal, seven flames round the rim, embers) |
| `cg_gauntletFx` | 0 | hot sparks that bounce off whatever the blade grinds (wall or player), the blade glowing hotter while it attacks (stock blade; the styles tint it their own way), a thin wisp of smoke off it afterwards |
| `cg_bfgFx` | 0 | lightning tendrils from the ball to surfaces within 170 units (three traces every 70 ms), green ionised vapour along the exact trajectory; impact: an expanding energy dome (a sphere on a player), a green scorch glow that cools over 5 s, arcs crackling over the ground for 1.6 s, green sparks |
| `cg_grenadeFx` | 0 | fuse light blinking faster as the 2.5 s fuse runs down, a warm casing, sparks at every bounce (`EV_GRENADE_BOUNCE`) |
| `cg_bulletFx` | 0 | MG, HMG, CG: barrel heat that builds with sustained fire (barrel model drawn hot, glows along the muzzle), a tracer that really flies every few rounds (25 %, HMG 34 %, CG 22 %, at 7000 u/s), the chaingun's spin-up ring, hot brass |
| `cg_shotgunFx` | 0 | an 85 ms cone of light through the dust in front of the muzzle with motes in it, sparks off metal and a dust puff off everything else where pellets land, hot shells |
| `cg_nailFx` | 0 | glowing nails with a short tracer, sparks where they land, nails left sticking out of the wall, cooling in about 2 s (detail 1: the newest 16 for 3 s; detail 2: 48 for 9 s) |
| `cg_proxFx` | 0 | armed mines pulse in their team colour and a faint sensor glint runs out of their face |
| `cg_weaponFxDetail` | 1 | 0 lite, the cheaper option: half the particles, no BFG dome shell (only its core flash), no halo round arcs, a single saw disc without blur copies or afterimages; 1 live play; 2 video: half as many particles again, a green light while the BFG dome grows, heat shimmer over hot barrels (with `r_shockwave`, not on the view weapon), the hot model overlay on every weapon, brass and nail (live play: only on the view weapon, a glow sprite elsewhere) and more stuck nails |
| `cg_gauntletDiscRadius`, `cg_gauntletDiscOffset` | 5, 1 | size of the style discs and how far in front of `tag_barrel` they sit, for other gauntlet models |
| `cg_gauntletWorldScale` | 1.8 | (FX-55) the styles seen on a body (third person, other players): the disc drawn this many times larger (1..4) with a wide halo in its colour, a light in that colour while it attacks (120 units, through the `cg_lightFx` budget when on), grind sparks and their flash in the style's colour (Plasma Saw cyan, Arc Disc violet-blue, Inferno orange) and half as many again. The view weapon keeps the size it had |
| `cg_weaponFxProfile` | 0 | 1: CPU time, counts and frame times; 2: also the A/B cost of drawing (drawn in every other block of 8 frames); `weaponFxProfile [reset]` prints them, so does the end of a demo |

The `*Fx` switches are 0 off, 1 on, 2 only during demo playback, like `cg_eventFx*`.
`weaponFxTest <bfg|grind|nail|grenade|shotgun|tracer> [count] [seconds]` spawns
the effect on what the view looks at, again every 400 ms (demo or sv_cheats).

How it works:

- **Determinism.** Every random choice is a hash of the entity, the snapshot's
  `serverTime` and the place, never `rand()`; emitters tick on fixed game time
  steps (BFG vapour every 16 ms evaluated on the missile's own trajectory,
  tendrils every 70 ms, gauntlet grind every 55 ms, crawling arcs every 35 ms).
  Particles are closed-form paths (gravity, linear drag) from birth; the first
  bounce off the world is traced once at birth (three traces along the curve,
  at most 96 traces a frame in all). Frozen demo frames stay still, timescale
  works, a seek back clears everything.
- **Drawing.** Everything is camera facing or flat quads collected in one array
  and sent with `trap_R_AddPolysToScene` at the end of the frame
  (`CG_WeaponFxFrame`, right after the view weapon): sparks, smoke, arcs,
  scorches, the shotgun cone and what sits on a weapon (discs, barrel glow, spin
  ring). Every sprite lives in one texture, `gfx/misc/wfx_atlas.png`, drawn by
  one premultiplied shader (additive sprites carry vertex alpha 0, smoke its
  coverage), so a frame is one batch, two while a BFG dome (its own wrapping
  texture) grows. That matters: opengl2 makes every batch or refEntity its own
  draw call of dynamic geometry, and on macOS (GL over Metal) that measured
  0.15 to 0.25 ms each; with ten shaders and sprite refEntities four players
  with Arc Discs cost 30 ms a frame, now about 0.5 ms. The view weapon's
  sprites are pulled towards the eye when a trace finds a wall in front of the
  muzzle: scaling about the eye keeps the picture and puts them in front of the
  wall, as the depth hack does for the gun. The only refEntities are the hot
  model overlays (the model again with `wfxHeat`; in live play only on the view
  weapon) and the stuck nails. No new render pass: the only pass touched is the
  existing shock wave pass, by the barrel shimmer at detail 2.
- **Hooks.** `CG_AddPlayerWeapon` (discs, heat, spin), `CG_Missile` (BFG ball,
  grenade, nail, prox), `CG_MissileHitWall` (impacts), `CG_ShotgunFire` (cone),
  `CG_Bullet` (tracers), `CG_AddFragment` (hot brass), `EV_GRENADE_BOUNCE`.
- **Which weapon emits.** A player's weapon is drawn twice for the player we look
  through (the unseen body and the view weapon); sparks, embers and crackles are
  emitted from the one that is seen.

Perf (Corvus, M5 Pro, GL over Metal, 1600x900, `perf.md` of the FX-52
evidence has the tables): drawing cost measured in-process (A/B blocks of
frames, robust to other programs' load), live play, detail 1, median of 3:
first person tour +0.01 ms, six bots with Arc Discs +0.21 ms (p99 +0.22),
chaingun +0.22, BFG +0.31 (p99 +0.32), BFG stress (six impacts every 400 ms)
+0.43 (p99 +0.35); under the 0.5 ms average / 1.5 ms p99 budget everywhere.
With every switch off the build is as fast as the base (timedemo, within 1 %).
`cg_weaponFxDetail 0` is the cheaper option (BFG stress +0.20 ms).
`cg_weaponFxProfile 2` repeats the A/B measurement in any demo.

Prototypes: the grenade, MG / HMG / chaingun, nailgun and prox looks are the
lighter prototypes the ticket asked for; the gauntlet styles and the BFG are
the full ones.

## Impact debris (FX-41)

`code/cgame/cg_impactdebris.c`. Rocket, grenade, prox and rail impacts throw
chips, sparks, embers and a little dust that fly, bounce, slide, settle and
fade; bullets and shotgun pellets throw a few too. Off by default.

| cvar | default | what |
|---|---|---|
| `cg_impactDebris` | 0 | 0 off, 1 on, 2 only during demo playback |
| `cg_impactDebrisBullets` | 1 | with the above on: machinegun, heavy machinegun, chaingun and shotgun impacts throw debris too (a few chips on stone, sparks on metal) |
| `cg_impactDebrisScale` | 1 | particle count, 0..2 |
| `cg_impactDebrisProfile` | 0 | 1: CPU time, counts, traces; `impactDebrisProfile [reset]` prints them and a checksum of the live state. 2: also a line per impact (time, weapon, material, distance), 3: also a line per frame that put a plan off (FX-41b). The profile also prints the trace budget (frames that used it up, runs, how long plans waited, how long a particle drew past its surface meanwhile) and the cost in microseconds a trace and for the ember lights |
| `cg_impactDebrisTraces` | 128 | world traces a frame at most, 8..4096 (FX-41b: was a fixed 48) |

`impactDebrisTest <rocket|grenade|rail|bullet|shotgun> [stone|metal|wood|dirt|snow|auto] [count] [seconds]`
throws debris on what the view looks at, again every 400 ms (demo or
sv_cheats 1; it ignores `cg_impactDebris` and `cg_occludedFx`) and prints the
distance, surface and light there.

- **Material** from the surface: a short trace at the impact reads its
  `surfaceFlags`. `SURF_METALSTEPS` or a metal impact event: metal (mostly
  sparks, a few dark flakes that glint as they turn); `SURF_WOODSTEPS`: wood
  (splinters); `SURF_DUST`: dirt (clods that hardly bounce, more dust);
  `SURF_SNOWSTEPS`: snow; anything else: stone (grey chips, dust, a few
  sparks from explosions). The material sets albedo, chip size, restitution,
  grip (tangential speed kept on a bounce) and sliding friction. Chips take
  the light grid's colour at the impact once (`trap_R_LightForPoint`,
  capped so a chip is never brighter than the wall it broke from).
- **Kinds**: chips (four faceted chip shapes and a splinter, new tiles in
  `gfx/misc/wfx_atlas.png`, drawn blended), sparks (streaks cooling white,
  yellow, orange, red), embers (fragments that streak while fast and cool
  from yellow-orange through red to a dark speck), dust (two to four thin
  puffs rolling out along the surface).
- **Physics**: closed-form paths (gravity, linear drag) per segment, no
  per-frame integration. A segment is checked by one trace along the chord of
  the next 0.22 s (first) or 0.32 s of the path, planned when the particle
  reaches it; on a hit the moment the curve meets the hit plane is bisected
  on the curve (no trace), so nothing dips into the floor. A bounce keeps
  `restitution` of the normal speed and `grip` of the tangential one; on a
  floor (normal z > 0.7) a weak bounce turns into a slide slowed by `mu * g`
  (one more trace for the slide, stopping at a wall). Chips rest 0.7..1.6 s
  and fade over 0.5 s. At most 5 traces per chip, 4 per ember, 3 per spark,
  `cg_impactDebrisTraces` (128) a frame (a plan over the budget waits; it is
  never planned differently, see "Trace budget" below). A particle out of
  traces fades out on its free path. Traces
  hit world brushes only (`trap_CM_BoxTrace`, model 0): never players or
  movers. 1024 live particles at most (the oldest go first).
- **Light**: while embers are hot, each impact adds one small warm light at
  their hot centre through `cg_lightFx` (`CG_LightFxDebris`, ranked below the
  blasts, culled like the impact light; 64 slots, taken only by impacts
  that throw embers). Nothing without `cg_lightFx`. The light is the embers'
  hot centre plus 6 units, which is not always in open space (FX-41b): it is
  walked from the hottest embers like any other light, see `cg_lightFxClamp`
  below.
- **Fairness**: no debris from an impact where `cg_occludedFx` culls the
  lights of hidden impacts (`CG_LightOccluded` at the impact, the same test
  as the impact's own light), and in live play nothing farther than 3000
  units (not in demos: impact events come before the frame's view is set,
  and a seek's prewarm steps would see them from elsewhere). Traces
  against the world only, so a chip never stops on an unseen player.
- **Determinism**: every random choice hashes the impact position, the
  snapshot's `serverTime` and the weapon; particles are born at the snapshot
  time in demos (at `cg.time` in live play, where a predicted rail is ahead
  of the snapshot). Nothing lives longer than 2.9 s, less than the 3 s a demo
  seek replays before its target (`r_smokePrewarm`, with `cg_smoke` on), so a
  seek rebuilds what continuous playback shows: the checksum of
  `impactDebrisProfile` matched over eight seek paths to the same frames of
  `fx49_16p`, forward steps of 0.5 and 1 s included. Without the prewarm
  (`cg_smoke 0`) a seek lands with no debris, as with the other effects. A
  seek back clears everything, noticed before the landing frame's impacts
  are born.
- **Drawing**: everything goes into the weapon effects' sprite batch
  (`CG_ImpactDebrisDraw` from `CG_WeaponFxFrame`, before the batch is sent):
  one draw call with the other FX-52 sprites. None of the quads faces the
  camera squarely, so none is a soft sprite: chips are flat fragments turning
  in 3D and lie flat in the floor plane at rest (seen square on, from right
  above, they tilt to 18 degrees off the view, lifted to stay out of the
  floor), streaks turn round their axis to the view direction (the one the
  renderer tests) and with glows lean 15 degrees off it, dust puffs too (lifted by half their size so the
  hard cut stays in their thin outer half). A soft quad in the frame costs a
  copy of the depth buffer, about 0.5 ms at 1600x900 on Apple GPUs; with
  the renderer change below, polygons that are not drawn soft no longer
  trigger that copy. Sprites smaller than 0.75 px keep that size with their
  coverage in the alpha, so far debris fades instead of flickering.
- **Renderer**: `RB_SoftSpritesAny` (tr_softsprites.c) now asks per surface
  whether it will be drawn soft (a camera facing polygon or a sprite entity)
  before copying the depth, instead of copying for any surface of a soft
  shader. What is drawn soft does not change (`r_softSpritesStats`: 0 hard
  sprites).

**Trace budget (FX-41b).** A burst of a rocket throws 80 to 150 particles that
each want a trace at once, so the old fixed budget of 48 ran out at every
impact. A plan that does not get a trace waits for the next frame; its
particle flies on its free path meanwhile, so if its segment was about to end
at a surface it is drawn a little past it until the plan exists, then takes
the bounce it was due (never a different one: the end state does not depend on
the budget, the `impactDebrisProfile` checksums of two caps at the same frame
are equal). Measured on Titan (live preset, 2560x1440, 25 to 40 s of real
time per row, cap 48; `evidence/ts_live.jsonl` of FX-41b): in a real Clan
Arena demo (ts_ca1, 584 to 624 s) the budget ran out in 8 of 25198 frames
uncapped (0.03 %), 9 of 5776 at 144 fps and 16 of 2437 at 60 fps (0.7 %), always
a single frame, the plan waited one frame (3 ms, 7 ms, 17 ms) and 0 to 3
particles in 40 s drew past their surface, for at most 21 ms. Blackcathedral
(240 to 280 s) is the same (7, 9, 16 frames). The stress scene (four rockets
every 400 ms at one spot) ran it out in 246 of 14984 frames uncapped and 326
of 1509 at 60 fps, in runs of up to four frames, waits of up to 50 ms and 620
particles drawing past a surface for up to 51 ms: that was the visible case
(chips sinking into the floor for a frame or three). At cap 128 the real
demos never run out (the busiest frame needs 58 to 76 traces) and the stress
scene does so in 12 of 1509 frames at 60 fps, none longer than one frame.
A trace costs 0.4 to 0.6 microseconds here, so the new worst frame (128) is
about 70 microseconds of CPU, against 25 for 48: chosen over spreading the
traces over frames, because spreading is what makes a particle pass through a
surface, and it buys nothing at that cost.

Perf: see the FX-41 `perf.md` (Corvus, fx49_16p, 16 bots on bloodrun).
On Corvus (M-series, 1280x720, `fx49_16p`, 3 runs of 25 s), live defaults
plus debris: the in-process A/B puts the drawing at 0.10 ms a frame on
average (p99 within noise), and the whole frame is 2.81 ms against 2.79 ms
with debris off; about 90 live particles, 0.006 ms CPU and under one trace a
frame. Video preset: 0.08 ms. Stress (`impactDebrisTest rocket stone 4`,
ten rockets a second at one spot, ~680 particles): 0.14 ms live, 0.25 ms
video, 0.03 ms CPU; there the 48 traces a frame ran out and plans waited (now 128, see above).

## Muzzle flash light with cg_lightFx (FX-26)

Stock adds the muzzle flash's dynamic light only while the flash model shows
(`MUZZLE_FLASH_TIME`, 20 ms), at full strength, so it pops on and off: in a
0.25x clip the floor's red went 4 -> 58 in one frame and back to 13 six frames
later. With `cg_lightFx 1` (`CG_LightFxMuzzle`, one per client) it rises from
30 % to full over 16 ms, holds while the flash shows and falls smoothly
(`(1-u)^2 (1+2u)`) over 90 ms after it, keeping the colour and radius it had
(`CG_AddPlayerWeapon` keeps positioning `tag_flash` while it fades).
`cg_lightFxMuzzle` still scales it. With `cg_lightFx 0` nothing changes.

## Rail beam light (FX-24)

`cg_lightFxRailBeam` (default `0`, archived; needs `cg_lightFx 1`) makes a rail
beam light its whole length in the shooter's rail colour (the forced
weapon/enemy colour when one is set, else `color1`) for the beam's life, and
fade with it. `> 0` scales the level (`1` is the tuned value). It works live:
`0` puts out beams already in the air, and turning it on lights them, so a
still can compare the same frame. A black rail (index 27, or a forced black
colour) gives no light. The impact keeps its own flash (`cg_lightFxRail`).

- Dynamic lights are points, so a beam is a row of them at fixed places
  (`cg_lightfx.c`, `lfxBeam_t`, 16 beams): one per 224 units, at most 8, each
  `1.3 x` the spacing wide (150..400 units). GL2's dlight falloff is flat to
  ~0.58 r, so the pools merge into an even band on a wall or floor 0..100
  units away (measured: no visible hot spots or gaps on blackcathedral).
  A capsule light was not used: GL2 draws dlights as a forward pass per
  surface and the smoke and sun-shaft shaders only take point lights.
- Level over age: attack 0.6 -> 1 in 16 ms, a white-hot flash
  (`exp(-age / 45 ms)`, rail colour mixed 55 % towards white) over a body that
  falls smoothly (`(1-u)^2 (1+2u)`, u = age / `cg_railTrailTime`) to zero just
  as `LE_FADE_RGB` ends the beam. Per-light level 0.55; radius grows 15 % with
  the flash. It follows `cg_railTrailTime`, not `cg_lightFxDuration`.
- Rank 1.8 in the frame's ranking (explosions 2.0, missiles 1.5, players 1.0).
  Beams fired along the same path share their light (same equaliser as
  explosions) instead of stacking.
- `CG_LightFxFlush` (all cg_lightFx lights): the budget edge (`cg_lightFxMax`)
  has a soft knee. A light fades with its score's margin over the first light
  left out, full at 1.6 x that score, but the knee never reaches above the
  light 4 places over the edge (`max / 4`, 1..4): when many lights weigh about
  the same (two beams, rocket spam) only the last few places fade, the top of
  the budget stays full. The edge rises at once and eases back down over
  ~150 ms. Under the budget nothing changes. Checked: 8..28 looping rocket
  lights at `cg_lightFxMax 16` never get darker as more are added, and stay
  steady frame to frame at 17.
- `tr_smoke.c` `Smoke_SetDlights` (both `cg_smoke 1` particles and `cg_smoke 2`
  volume take 16 dlights): the scene's dlights are ranked by what they give
  the smoke (brightness, reach into the smoke's bounds: the puffs drawn this
  frame, or the active volume) and those that cannot reach it are left out,
  with the same 4-place soft knee at the 16 cap. A rail beam visibly tints
  nearby smoke in both modes.
- GL1 / Vulkan: the same point lights through their classic dlights; they
  work but are much fainter (colour capped at 1, projected dlight model).

- With `cg_railStyle 2` (FX-26) the spiral's rings live `600 + i/2` ms, `i`
  counted from 20 units past the muzzle, so they outlast the 400 ms core. Each
  light of the row then fades over the life of the beam where it sits
  (`max(cg_railTrailTime, rings there)`), and the beam stays until its far end
  is gone. When an `.fx` trail script replaces the drawn trail, the light keeps
  `cg_railTrailTime`.

`lightfxtest <n> beam` puts `n` (1..16) looping beams side by side from the
view to where it looks, staggered through their life, in your `color1`, at
`cg_lightFxRailBeam` (or 1 when it is 0); `lightfxtest 0` clears. Combine with
`lightfxstats reset` / `lightfxstats` to measure.

Cost (RTX 4070, 2560x1440, enhanced GL2 set, MSAA 8, `cg_lightFxMax 16`, frozen
demo frame on blackcathedral; `com_maxfpsUnfocused 0`, two runs each):

| case | avg frame | fastest half |
|---|---|---|
| cg_lightFx 1, no beams (16 lights already) | 4.8-5.1 ms | 3.7-4.4 ms |
| 4 looping beams | 5.1-5.2 ms | 4.1-4.3 ms |
| 16 looping beams (budget all beam lights, ~290 u each) | 6.2 ms | 5.9-6.0 ms |
| 16 beams, `cg_lightFxMax 32` | 6.1-6.3 ms | 5.9-6.0 ms |

The GPU cost is the dlight passes: the budget caps how many, wide beam lights
touch more surfaces than the halos they replace. CPU: at most 16 x 8 lights
and a 16-beam equaliser per light, negligible.

### Lights in open space (`cg_lightFxClamp`, FX-34c)

The light of an impact sits 14 units off the surface it hit, and a missile's
light sits on the missile. Either can end up inside a brush: the 14-unit push
along the normal runs into a nearby surface at a corner (a step against a pillar,
a 45 degree trim), and a missile that hit a wall is still drawn for a frame or
two, extrapolated into the brush, before the snapshot that removes it arrives
(a grenade does the same across a bounce). A light in there lights, and with the
dynamic-light shadow maps shadows from, the wrong side of the surface.

`cg_lightFxClamp` (archived, default `1`; needs `cg_lightFx 1`):

| value | what moves |
| --- | --- |
| 0 | nothing |
| 1 | a light that is **inside a brush** |
| 2 | also a light in open space but **past a wall** the path to it crossed (a thin wall, a floor) |

Each light is walked with one `CG_Trace` (point, `MASK_SOLID`) from a point known
to be open to where it wants to be: for an impact, the impact point pushed 1.5
units along the normal (then 0.5, then the point itself, when that is in solid
too) to the 14-unit place; for a missile, where its own trajectory had it up to
100 ms ago (never before the trajectory began) to where it is now. A clear path
leaves the light exactly as it was (same floats), a blocked one stops it 2 units
short of what the path hit. Lights that have no open start point are left alone
and counted.

Measured on four busy bot demos (fixed 8 ms frames, `fixedtime`, so every run is
the same): 1 of 1106 impact lights and 166 of 9932 frames of missile lights
(1.7 percent) were inside a brush, and another 1 impact light and 73 missile
frames (0.7 percent) were past a wall; with clamp 0 and 1 the lights sent to the
renderer have the same origins and radii in every frame except those lights
themselves. Cost: 0.16 to 0.3 microseconds a trace, about one trace a frame; far
below the millisecond clock.

**Ember lights (FX-41b).** The warm light of an impact's hot embers
(`CG_LightFxDebris`, FX-41) sits at the embers' heat-weighted centre plus 6
units. The embers spread (some over a ledge, some on a step or round a pillar), so
that point is often in a brush or past a wall: with the FX-41 debris on, 1.8 %
of the ember-light frames of a real Clan Arena demo (ts_ca1, 584 to 624 s)
were inside a brush (and 0.5 % past a wall), 0.4 % on blackcathedral, 0.05 % on
the stress scene (four rockets every 400 ms in an open pit), none on
`fx49_16p`'s real play. It goes through the same walk (`kind` `ember` in the
debug lines, one trace a frame per burst in view, culled like the others): the
start is the hottest of the embers that still have traces left (they are in
open space; the two next hottest if that one is in solid), the light stops 2
units short of what the path hits, lights in the open are not touched (every
light sent to the renderer matched bit for bit between clamp 0 and 1 over 838
fixed 8 ms frames, 7974 of 8007 identical, the rest are the moved ones and 5
rocket lights clamped by FX-34c). `lightfxstats` counts them with the other
kinds. The cost is 0.001 to 0.007 ms a frame (the light path is timed in
`impactDebrisProfile`).

Debug (`cg_lightFxDebug`, not archived): 1 prints a line per frame in which a light
was inside a brush, behind a wall or had no open start point; 2 a line per light
(also with `cg_lightFxClamp 0`, where the lights are only counted); 3 lists every
light sent to the renderer; 4 draws a red dot where a light was and a green one
where it went (or would go). `lightfxstats` adds the totals since
`lightfxstats reset` and the most traces of one frame.

`lightfxclamp` (console): `scan [n]` finds the corners of the map the view sees
(n rays; it lists the pushes that end in a brush or past a wall, with the
`place` line and a `cg_demoCam` to look at each), `place <weapon> <x y z> <nx ny nz> [age]`
holds the explosion light of a shot at that point still (through the same
`CG_LightFxImpact`), `missile <x y z> <vx vy vz>` holds a rocket's light where a
missile travelling so would be 100 ms into its flight, `bench [n]` times the
clamp, `clear` removes them.

## Rail trail styles 3 to 6 (FX-46)

`cg_railStyle` (archived, `1` to `6`, default `1`) now also has four trails
drawn by `code/cgame/cg_railstyles.c`:

| Style | Name | What it does |
| --- | --- | --- |
| 3 | Hypersonic | white-hot core in a team-colour glow; a cone of shocked air whose tip sweeps from the muzzle to the impact in 70 ms and bends the view for 460 ms (`r_shockwave`); then a thin condensation trail that curls round the line as one, drifts with a per-shot wind and evaporates within 0.4 to 0.55 of the trail time (at most 800 ms); its puffs are lit by the world (light grid at 9 points along the shot) and by the beam: tinted towards the rail colour and glowing with it while the beam is bright |
| 4 | Quantum Spiral | only the rail's two colours: a core and its glow in the core colour, with a tight double helix (one strand per colour) inside the beam that unrolls in 45 ms; sparks of one colour or the other are born on the beam's axis, white-hot, add to the beam for a moment and then drift a few units out from it in random directions as they die |
| 5 | Frozen Lightning | a thin, erratic trunk (its zigzag keeps detail down to the smallest segments) with very thin, short branches and twigs that stay close to it; it flickers three times (35 ms each), freezes, holds (a quarter of the trail, at most 220 ms) and then melts from the tips inwards, each melting tip glinting |
| 6 | Reality Tear | a hairline slit along the shot (2 units half-width, up to 2.5 times that far away): the world beside it is pushed aside and the gap shows it again split into its colour channels, with glowing edges (`r_shockwave`); it closes from both ends at 45 % of its life, leaving a fading scar; crystal shards spin off the impact surface |

- Each shot keeps only its ends, colours, birth time and a seed (from the game
  time and the impact point). Every frame it is drawn from scratch out of its
  age: the same game time gives the same picture however frames fall, it
  follows timescale, pauses and seeks, and a demo plays it identically (two
  recordings of the same span are bit-identical).
- All of a style lasts `cg_railTrailTime` (e.g. 1500), like the stock trail;
  the short parts (flash, shock, tear) have fixed times inside it.
- Drawn as camera-facing polygons in five batches (`scripts/ioql_railstyles.shader`,
  textures from `code/tools/gen_railfx_textures.py`), at most a third of
  `r_maxpolys`. Lines and dots keep at least 1.5 px and dim as much as they
  widen, so far trails do not flicker; puffs, sparks and the bolt's glow near the
  camera fade out, so the shooter's own view is not filled.
- The refraction rides the existing shock wave pass of renderergl2 as two new
  kinds along a line (`RT_SHOCKWAVE` frames 3 and 4, see `tr_types.h`): the
  pixel's view ray is solved against the segment, and the distance between
  them takes the place of the distance from a blast. Same switches as the rail
  impact ring (`r_shockwave`, `cg_shockwave`); off, or with another renderer,
  the drawn part still reads (the tear draws a dark sliver instead).
- Black rails (colour 27 or a forced black) keep the stock trail: these styles
  are made of light. An `.fx` trail script still takes precedence.
- `railstyletest [count] [seconds] [interval]` fires a fan of rails from just
  in front of the view (demo or `sv_cheats 1`): tuning stills and the stress
  case in `perf.md`.
- Not here: the volumetric vapour (`cg_smoke 2`, "Ion Vapour") needs compute
  shaders, so it is left for the Linux build.

## Ambient particles and the `particle` command (FX-01)

Ambient particles (`cg_ambientParticles`, code/cgame/cg_ambient.c) are defined
by .fx scripts, not by a separate format:

- Scripts: every `scripts/particles/*.fx` in alphabetical order, then
  `scripts/particles/maps/<map>.fx`; a later block with the same name
  replaces an earlier one. Shipped: `content/pak01/scripts/particles/ambient.fx`
  (its header documents every setting).
- Hooks: `ambient/dust`, `ambient/lava`, `ambient/flame`,
  `ambient/surface/<shader>` (per-shader override; empty block = off).
  A hook runs once per particle birth with `origin` (birth spot) and `dir`
  (surface normal, up for dust).
- New command `particle [{ settings }]`: hands the current ScriptVars (origin,
  velocity, color, alpha, size, shader) plus the block settings (life,
  endColor, endAlpha, endSize, glow/endGlow, fades, gravity, drag,
  turbulence, drift, flicker, twinkle, stretch, minPixels, rate...) to a native
  pool. Motion and fading per frame are native, so only births cost script time.
  It also works in any other .fx script (impacts, teleports).
- Scripts are kept in their own buffer (not EffectScripts), so `fxload` does not
  drop them; `CG_FX_SetExtraScriptRange` lets them use the token cache.
- After a hook has 16 recent results only one birth in 8 runs its script; the
  others copy a recent result to their own spot.
- Commands: `particlesReload` (re-read scripts and rescan the BSP),
  `particlesList`. `cg_ambientParticleDebug 2` prints cost and script runs.
- Shaders: `ioqlAmbientMote` (additive) and `ioqlAmbientParticle`
  (premultiplied: colour = light added, alpha = coverage), so one particle can
  go from glowing ember (glow 1) to dark ash (glow 0).

### Zones (FX-02)

`content/pak01/scripts/particles/zones.fx` (its header lists every hook) gives
the default looks of zones found in the map at load:

- From the BSP surfaces: water tops (`ambient/water/steam`, `.../drip` born on
  the roof above the water, `.../insect`) and slime (`ambient/slime`).
- From the entity lump (trigger brush bounds from the models lump):
  `trigger_push` → `ambient/jumppad` (dir = push direction, parentVelocity =
  launch velocity as AimAtTarget computes it, end = landing spot);
  `trigger_teleport` → `ambient/teleporter` and `ambient/teleporter/exit`;
  `trigger_hurt` (not over lava/slime) → `ambient/hurt` (flies).
- Volumes around the camera: `ambient/underwater/bubble|speck` in water,
  `ambient/outdoor/dust|leaf|smoke` where the sky is straight above (one
  upward trace per 64-unit cell, cached; off with a space sky).
- parentOrigin is the zone centre. Rates: per 64x64 of surface, per trigger
  (pads, teleporters), per 64x64 of footprint up to 256x256 (hurt), per
  64x64x64 cell (volumes).
- New `particle` settings: `swirl` (rad/s around the zone's vertical axis),
  `spin` (rad/s on screen), `lit` (0..1 tint by the light grid at birth),
  `collide 2` (dies out of water).
- One cvar per family, default 1: `cg_ambientWater`, `cg_ambientUnderwater`,
  `cg_ambientJumppads`, `cg_ambientTeleporters`, `cg_ambientHurt`,
  `cg_ambientOutdoor` (lava/flames stay under `cg_ambientEmbers`).
- Sprites `ioqlZoneFly|Leaf|Bubble|Spark|Drop|Wisp` (scripts/ioql_zones.shader)
  are drawn by `code/tools/gen_zone_sprites.py`.

### Fish, hell skies, fog pits, splashes (FX-06)

- `ambient/underwater/fish` (`cg_ambientFish`, default 1 under
  cg_ambientParticles): the script runs once per school and is captured
  (not pooled); fish have their own native state in cg_ambient.c
  (`ambFish_t`, `ambSchool_t`, at most 96 fish / 16 schools, a third of
  that per density 1). Each school heads for a goal in the water that it
  can reach in a line; fish steer to it with cohesion, alignment and
  separation, flee from the camera and players within `flee` units (the
  school then picks a goal away from the threat and keeps it 2.5 s), and
  slide along walls when the way out leaves the water. A probe ahead turns
  them before the water ends; a fish that ends up out of it goes back to
  its last spot in the water and dies after 1.5 s out. `rate` is schools
  per 64x64x64 of water around the camera; a reset fills the water with as
  many as a life of births would leave. The sprite (`ioqlZoneFish`) has
  four frames of the swim cycle stacked; the draw faces the head along the
  motion on screen, keeps it level and keeps the side it faced when it
  swims at the camera. New particle settings `school` and `flee`.
  `particlesList fish` prints each school (distance from the camera, speed,
  panic) and an underwater setviewpos to watch it.
- Hell or fire skies (sky shader name has hell, fire, inferno, lava, magma,
  volcan or brimstone: ra3map1's fira3/firesky*, ts_ca1's tim_hell,
  leftbehind's hellsky2bright): `ambient/outdoor/hell/ember|ash|smoke`
  replace `ambient/outdoor/dust|leaf|smoke` when those blocks exist.
- trigger_hurt whose top (−16..+64) overlaps a fog volume's bounds (fog
  brushes' axial planes, LUMP_FOGS/BRUSHES/BRUSHSIDES/PLANES) run
  `ambient/hurt/fog` (embers) instead of the flies. The load line prints
  "N hurt zones (M in fog)".
- Splashes: a particle of hook X that dies by collision crossing a liquid
  surface runs `X/splash` just above it (the surface is bisected between
  where it was four frames ago and where it is; at most 8 a frame).
  Shipped: `ambient/water/drip/splash` (ripple and droplets),
  `ambient/underwater/bubble/splash` (ring). New particle setting `flat 1`
  lays the quad on the water (`ioqlZoneRipple`).

### Zone tweaks (FX-11)

- Hurt zones: a small trigger_hurt (up to 128x128) with a flame inside is a
  burning torch, not a pit (ra3map1's six hurt zones are its torches): it is
  left out. The load line counts them ("N on torches left out").
- Flies (`ambient/hurt`) use `ioqlZoneFlyGlint` (dark body, wings with bright
  front edges and a glint) with `twinkle`, so they flash as they turn, and
  three times the rate. A hurt zone whose top is dark (light grid mean under
  64, `AMB_DARK_LIGHT`) runs `ambient/hurt/dark` instead (glinting flies that
  depend less on the light). Real pits with flies: eviscerated's grinders;
  most other pits are fog pits.
- Fog pits: particles of a fogged hurt zone are born up to the top of the fog
  (at most 384 above the trigger) and three in four within 200 units of the
  camera (and 120 of its height when it is in that range), since fog hides
  everything farther; `ambient/hurt/fog` embers are bigger and brighter.
- Fish: missiles (ET_MISSILE) in the water scare them from twice `flee`;
  missile hits and misses (EV_MISSILE_*) and bullet hits (EV_BULLET_HIT_WALL)
  in the water or right on it (24 units) make every fish within 320 units
  (rocket, grenade; 400 BFG, 120 plasma, 80 bullets and the lightning gun,
  whose hits come as missile events with weapon 0) dash away and their
  school make off; each event is taken once (per entity, by event and spot).
  Rockets, grenades and the BFG also run `ambient/underwater/blast` there (a
  burst of bubbles, which ring at the surface through its /splash). `cg_ambientParticleDebug 3`
  prints each such event.
- Fish probe the water (ahead, above, where they are) every other frame:
  about half the point-contents calls. The debug line prints water probes a
  frame, splashes and blasts.
- `particlesList fish` viewpoints are in mid water, up off the floor (at
  least 48 over it and 20 under the surface, a little above the school) and
  print the pitch to look at the school with; `particlesList zones` labels
  hurt zones "hurt fog" or "hurt L<light>", and lists water again (a
  `VectorCopy(..., seen[n++])` macro bug skipped it).
- Splashes: `ambient/water/ripple` (an unseen drop born just over the water
  that falls in; its /splash is a ring), drips twice as often.
- Slime by colour: slime whose shader name has blue, red, yellow, purple or
  orange runs `ambient/slime/<colour>` when that block exists
  (troubledwaters' blue and red channels, `surfaceparm slime`, look like
  glowing water); shipped: blue and red.

## Event effects (FX-03)

code/cgame/cg_eventfx.c runs .fx hooks on game events, each behind its own
cvar (0 off by default, 1 on, 2 demos only):

- `cg_eventFxTeleport`: `event/teleport/in`, `event/teleport/out`,
  `event/respawn` (EV_PLAYER_TELEPORT_IN with no TELEPORT_OUT from the same
  client in the last 250 ms is a respawn). Only when cg_fxfile has no
  `player/teleportIn|Out`; the stock flash and sound still play.
- `cg_eventFxImpacts`: `event/impact/<metal|stone>[/<weapon>]` from
  CG_MissileHitWall (missiles, bullets, pellets; not flesh, LG or grapple).
  Metal comes from EV_MISSILE_MISS_METAL or a short trace for SURF_METALSTEPS.
  At most 8 per frame (a shotgun blast is 20 pellets).
- `cg_eventFxRail`: `event/rail/impact`, colour1 = rail colour.
- `cg_eventFxLightning`: `event/lightning/hit` when CG_LightningBolt's trace
  ends on a client, every 45 ms per target; not on your own body in 1st person.
- `cg_eventFxJumpPad`: `event/jumppad`, after the stock puff.
- `cg_eventFxDistance` (3000) culls far events, `cg_eventFxDebug 1` prints
  each hook run with cg.time and distance.
- Scripts: every `scripts/events/*.fx` (shipped `events.fx` documents the
  inputs), own buffer outside EffectScripts, no token cache (events are rare).
  `eventFxReload`, `eventFxList`, `eventFxTest <hook> [dist] [strength]`.
- Sprites: `ioqlChip` (premultiplied stone chip) and `ioqlArc` (beam glow),
  generated by code/tools/gen_eventfx_textures.py.
- Gore (cg_gore): CG_BloodSplatEffectDir sprays along the shot (missile hits
  use -normal, bullets shooter->hit); EV_PAIN after a rail line passing within
  40 units or a lightning hit in the last 200 ms adds CG_GoreSplash.
- Predicted local rails now also get CG_ShockwaveImpact (cg_predict.c).
- `cg_explosionShake` (0): rockets, grenades and BFG within 384 units shake
  the view up to that many degrees (cg_shockwave.c, applied in
  CG_CalcViewValues). Independent of r_shockwave. `cg_explosionShakeMode`
  (2) says where: 0 never, 1 always, 2 only during demo playback (the
  default, so a shake set for movies stays out of live play).
  `shockwavetest [count] [seconds] [distance]` (kind 0) also shakes once, so
  the mode can be checked anywhere: with `cg_explosionShake 8` a blast 64
  units ahead moved the view 98 px (of 1280) in a demo at mode 2, 18 px in a
  devmap game at mode 1, and 0 px in the game at mode 2 and the demo at 0.

## Plasma bolts (FX-47)

`cg_plasmaStyle` 3..7 replaces the plasma sprite with a ray-marched blob:
3 goo (the main style), 4 star core, 5 electric jelly, 6 liquid mercury,
7 void shard (4..7 are prototypes). 1 and 2 are unchanged.

- cgame (code/cgame/cg_plasma.c): CG_Missile hands WP_PLASMAGUN to
  CG_PlasmaBolt, which sends one `RT_PLASMA` refEntity per bolt (fields in
  tr_types.h). CG_MissileHitWall / CG_MissileHitPlayer call CG_PlasmaImpact:
  an impact record (also sent as RT_PLASMA with oldframe 1 for the
  implosion and pop), marks, a light pulse unless cg_lightFx already gave
  one, and particles. Particles (droplets, sparks, beads, splash, infall)
  are evaluated in closed form from their birth, seeded by entity number or
  impact position and time, and trail drops are born at fixed game-time
  steps, so a demo replays and seeks the same. A seek back clears them
  (CG_PlasmaClear from CG_DemoRewind). Jelly arcs are camera-facing strips.
- The cgame sends RT_PLASMA only when the ROM cvar `r_plasmaCaps` is 1;
  otherwise (opengl1, Vulkan, no FBOs, `r_plasma 0`) it draws additive and
  darkening sprites (CG_PlasmaFallbackBolt) with the same particles and marks.
- Renderer (code/renderergl2/tr_plasma.c, glsl/plasma_*.glsl): bolts are
  gathered per scene (max 64) and drawn by RB_PlasmaBolts after the heat
  haze and before sunrays/bokeh/DOF/film. One blit copies the union of the
  bolts' screen boxes to screenScratchFbo, then one draw call covers every
  bolt quad; per-bolt data goes in `u_Blobs[64]` (mat4) and
  `u_BlobInfos[64]`, indexed by position.z. A per-bolt FBO switch or VAO
  upload cost ~0.1 ms per bolt on Apple's tiled GPU; the batch does not.
- The shader marches a signed distance per style (20 steps, 8 with
  `r_plasmaQuality 0`), shades it, and bends the copied scene around the
  bolt (lensing at theta - thetaE^2/theta). The bend is depth-gated: a pixel
  whose scene depth is in front of the bolt is never moved or sampled, so a
  player in front is never hidden or smeared.
- Every style shares a neon emissive layer (`Neon()` in plasma_fp.glsl):
  a white-hot centre and a halo in the tint out to GLOW_K (3.4) radii, and
  never smaller than 1.8% of the view height on screen, so a far bolt reads
  at least as well as the classic sprite. The pass runs after the tone map,
  so the halo is the bloom: it does not depend on r_hdr. The void keeps its
  core black inside a neon rim, and its disk's tilt, precession, spin and
  particles come from the bolt's seed. The flight direction always reaches
  the renderer (a stretch of at least 0.002). Mercury's beads glow through
  a second, additive stage in plasmaFx/bead.
- `R_ScenePassWanted` asks for the render target when `r_plasma` is on and
  cg_plasmaStyle >= 3, so a config with r_enablePostProcess 0 still gets the
  pass after a vid_restart (the cgame prints a hint once).
- Measuring: `r_plasmaProfile N` (GPU timer of the pass, noisy on macOS),
  `r_frameStats N` (frame times), `cg_plasmaStats 1` (counts per frame) and
  `plasmatest [count] [style] [dist] [seconds]` (fixed load in a demo).
  Numbers in perf.md.

## Current repair status (2026-11-21)

This section supersedes the historical notes below, including the old DLL-size
expectations and the list of broken emitter features. Visual confirmation in-game
is still required; no game or server was launched during this repair.

### Fixed and checked

- Rail hooks now populate `parentOrigin`, `parentEnd`, `parentDir`, shooter data,
  and rail colors. Madir's helix previously used a zero parent origin.
- Replaced the approximate FX update branch with Wolfcam's emitted-entity
  lifecycle, adapted for this cgame: per-entity snapshot restoration, lifetime
  interpolation, movement, bounce/impact state, distance cursors, sink behavior,
  color/alpha fade, size, rotation, direction, and light/sound/script dispatch.
- Creation snapshots remain intact. Per-frame offsets/fades no longer compound.
  The old disabled field-copy blocks were obsolete: the existing `memcpy` already
  preserved all script fields; missing copies were not the cause.
- Distance and impact children preserve their parent's model/size/color/velocity.
  Distance emitters preserve fractional spacing between updates. Child emitters
  begin at their own `lerp = 0`.
- Movement commands after a rendering command now initialize the emitter too.
  This fixes Madir's lightning `Sprite` followed by `moveBounce`.
- Gravity remains a time-based trajectory between bounces. Collision reflection
  uses the falling velocity rather than the original launch velocity; particles
  dropped from rest now rebound upward.
- Model direction/angle/axis mode is retained in cgame and its axes/scaling are
  rebuilt for animated script values. `emitterf` gets its final update.
- Increased the entity budget to Wolfcam's 14-bit capacity (16,383 renderer
  entries, 16,380 local entities). All three renderers now use 64-bit draw/lit
  sorting keys, including sorting, batching, and shader-index fixups. This costs
  additional memory but prevents a single dense long rail from evicting its core
  or being truncated at the former 512/1,023/4,095 limits.
- Allocation during emitter execution cannot evict its active parent or corrupt
  the local-entity traversal cursor when the pool fills.
- Rail-ring geometry now initializes vertex alpha in OpenGL1, OpenGL2 and Vulkan.
- FX loop-sound allocation resets each frame. Added missing compatibility
  prototypes, including the pointer-returning `String_Alloc` declaration.
- Removed unconditional per-entity per-frame debug writes from the old loop.
  FX file reads now terminate cleanly at EOF even if the filesystem leaves the
  destination byte unchanged.

### Verification

- Windows x64 Release solution build with VS 2022 / v143: passed. Existing compiler
  warnings and optional Vorbis DLL copy notices remain; compilation/linking passed.
- `git diff --check`: passed.
- `tests/fx_regression.c` links the actual cgame objects with mocked engine
  syscalls. It does not initialize an engine, map, renderer, Steam, or server.
  It checks rail parent coordinates, non-compounding offsets/fades, gravity,
  bounce, distance blood emission, impact marks/sounds, model axes/scale,
  emitter expiry, light-state isolation, commands after `sprite`, and pool
  exhaustion while an emitter is updating.
- The same harness loaded the user's existing local `madir.fx`: all four effects
  parsed; an 8,192-unit rail retained and submitted its beam plus all 10,240 rings
  at the shot coordinates; gibs created 11 models and emitted blood sprites.
- `python tests/renderer_sort_regression.py` compiles the actual radix sort and
  rail-disc functions from each renderer against minimal test data. All three
  pass high-bit sorting, stable equal-key ordering, ring geometry and vertex alpha.
- Fresh engine executables, renderer DLLs, cgame/game/UI DLLs and `iobin.pk3` are
  staged in `build/openql-windows-x64/`, with SHA-256 verification against
  `build/Release/x64/`. Optional FX asset packs and the user's script are untouched.

### Runtime follow-up and limits

Restart the staged client, keep `cg_fxCompiled 0`, and run
`fxload scripts/madir.fx`. Check rail origin/length/fade, gib movement and blood,
wall marks, and lightning particles. Automated tests validate simulation and
renderer inputs; they do not establish visual parity with Wolfcam.

JIT behavior, missing player/reward hooks, external-force support, and a standalone
`death` command remain outside this repair. The historical note suggesting a full
Wolfcam death-command port should not be read as an implemented feature. Very
large or overlapping scripts can still exhaust the finite entity budget.

The repository remains uncommitted. No proprietary assets were added or bundled.

---

## Historical implementation notes (before the repair)

## 1. Current status

### Working / verified by logs

- `.fx` files load at runtime with:
  - `fxload [path]`
  - `fxlist`
  - `fxlog`
  - `clearfx`
  - `fxmath`
  - `runfx <name>`
- `scripts/madir.fx` parses successfully:
  - 4 named effects: `player/gibbed`, `weapon/rail/trail`, `weapon/lightning/impact`, `player/quad`
  - `gibbed=1`
  - `railTrail=1`
- Rail hook runs and creates FX local entities.
- q3mme renderer entity types are being submitted (`type=10` beam, `type=11` rail rings).
- Gib model entities are created (`model=116..125`) and now pass the submission check.
- `pak01.pk3` supplies:
  - `dlc_gibs/` gore models and blood textures
  - `models/gibsq3/*.md3` aliases
  - `q3gibs`, `q3bloodMark`, `q3bloodTrail` shaders
  - `sound/player/gibsplt1.wav`, `gibimp1/2/3.wav`
  - the shipped `example.fx`, `flesh.fx`, and `q3mme.fx` scripts
- Debug logging goes to `fxdebug.log` via `FS_APPEND_SYNC`.

### Still broken / incomplete

- **Rail visual is still wrong** compared with Wolfcam/q3mme. It is no longer invisible, but the shape/rings/beam do not match the `.fx` script.
- **Gibs may now render but movement/blood are incomplete.** The physics helper was added, but it was only just staged; verify it. Blood/distance emitters are not ported.
- **Local-entity emitter lifecycle is still a simplified approximation.** This is the primary root cause of both the rail mismatch and incomplete gibs.
- JIT compiler (`cg_fxCompiled 1`) is untested.
- Several player-specific script slots are not hooked.
- `RT_MODEL_FX_*` are still aliases to `RT_MODEL` (axis is computed in cgame). This is probably acceptable but not a literal renderer port.
- OpenGL2/Vulkan q3mme surface code compiles, but visual verification is missing.

---

## 2. Critical staging gotcha (this wasted a lot of time)

There are two build trees:

- Build output: `build\Release\x64\`
- Staged game: `build\openql-windows-x64\`

The staged cgame can be **stale** even after a successful build. At one point:

- `build\Release\x64\baseq3\cgamex86_64.dll` = `1,479,168` bytes (new)
- `build\openql-windows-x64\baseq3\cgamex86_64.dll` = `1,477,632` bytes (old)

That is why "nothing changed" after adding physics and q3mme renderer types: the game was loading the old cgame.

**Always verify after staging:**

```powershell
Get-Item `
  build\Release\x64\baseq3\cgamex86_64.dll, `
  build\openql-windows-x64\baseq3\cgamex86_64.dll |
  Select-Object FullName,Length,LastWriteTime
```

Current expected cgame size after the physics build: **1,479,168 bytes**.

If the game is running, Windows locks the DLL. Do not kill the game. Either ask the user to close it, or stage as `cgamex86_64.dll.new` and move it after the process exits.

Renderer DLLs must be staged too:

- `opengl1x86_64.dll`
- `opengl2x86_64.dll`
- `vulkanx86_64.dll`
- `openql.x86_64.exe` / `openql-vulkan.x86_64.exe` when engine code changes

---

## 3. Build

Windows x64 Release with VS 2022:

```powershell
msbuild misc\msvc\openql.sln `
  /p:Configuration=Release `
  /p:Platform=x64 `
  /p:PlatformToolset=v143 `
  /m
```

Build logs are under `build\logs\`.

The cgame project is:

`misc\msvc\cgame.vcxproj`

New files were added to both MSVC and `Makefile`.

---

## 4. Architecture

### Load path

```text
fxload [file]
  -> CG_FXLoad_f
  -> CG_ReloadQ3mmeScripts(file)
     -> CG_RemoveFXLocalEntities(qtrue, 0)
     -> CG_FreeFxJitTokens()
     -> memset(EffectScripts)
     -> CG_ResetFXScripting()
     -> CG_ParseQ3mmeScripts(file)
     -> log summary (fxdebug.log)
```

`cg_fxfile` is a cvar. `CG_Init` calls:

```c
CG_FX_RegisterCommands();
CG_ReloadQ3mmeScripts(cg_fxfile.string);
```

### Execution path

```text
game event (rail / gib / impact / teleport / ...)
  -> CG_FX_RunScript / CG_FX_RunImpactScript / CG_FX_RunRailScript
     -> CG_ResetScriptVars()
     -> populate ScriptVars (origin, dir, velocity, cent data, ...)
     -> CG_RunQ3mmeScript(script, NULL)
        -> interpreter tokens
        -> CG_FX_* helpers
        -> CG_AllocFxEntity / CG_AllocLocalEntity
  -> CG_AddLocalEntities()
     -> FX local entity update / render
```

### Script data

`EffectScripts` is a large static struct in `cg_fx_scripts.c`:

- `gibbed`, `thawed`, `jumpPad`, `headShot`, `bubbles`
- `playerTeleportIn/Out`
- `playerTalk`, `playerConnection`, `playerFlight`, `playerHaste`, `playerQuad`, `playerFriend`
- player medal scripts
- player head/torso/legs trails
- `weapons[WP_*]` with:
  - fire
  - flash
  - projectile
  - trail
  - impact
  - impactFlesh
- JIT token pointers

Loading summary in `fxdebug.log` is the fastest way to confirm what the parser actually assigned.

---

## 5. File map

### New cgame files

| File | Role |
|---|---|
| `code/cgame/cg_fx_scripts.c` | Wolfcam interpreter/parser, script vars, FX helpers, local entity creation, JIT scaffolding. |
| `code/cgame/cg_fx_scripts.h` | `ScriptVars_t`, `positionData_t`, `leFXType_t`, `effectScripts_t`, prototypes. |
| `code/cgame/cg_fx_compat.c` | Wolfcam compatibility adapters, FS log, run helpers, sound wrappers, low-priority stub, math helpers. |
| `code/cgame/cg_fx_compat.h` | Adapter prototypes, cvar externs, aliases. |
| `code/cgame/cg_fx_commands.c` | `fxload`, `fxlist`, `fxlog`, `clearfx`, `fxmath`, `runfx`, gib entry point. |
| `code/cgame/cg_mem.c` / `.h` | Native allocation wrappers used by the FX code. |

### Modified cgame files

| File | Changes |
|---|---|
| `cg_local.h` | Include guard, FX include, extended `localEntity_t`, `centity_t`, `cg_t`, globals, cvar declarations. |
| `cg_main.c` | `cg_fxDebug`, `cg_fxCompiled`, `cg_fxfile`, FX init/reload calls, shutdown close log. |
| `cg_event.c` | Hooks for gib, thaw, jump pad, teleport in/out, awards/headshot. |
| `cg_weapons.c` | Fire, muzzle flash, wall/flesh impacts, bullets, rail, lightning, grapple. |
| `cg_ents.c` | Projectile and missile trail scripts. |
| `cg_players.c` | Legs/torso/head trails, flight, haste, quad. |
| `cg_effects.c` | Water-bubble script. |
| `cg_localents.c` | FX local entity update/render, physics, debug logs, emitter loop. |
| `cg_consolecmds.c` | Fallback dispatch to `CG_FX_Command`. |

### Renderer / engine changes

| File | Changes |
|---|---|
| `code/renderercommon/tr_types.h` | Added `float width` to `refEntity_t`; added q3mme entity types. |
| `code/renderergl1/tr_surface.c` | q3mme surface functions. |
| `code/renderergl1/tr_main.c` | New entity types in `R_AddRefEntityToScene`. |
| `code/renderergl2/tr_surface.c` | q3mme surface functions. |
| `code/renderergl2/tr_main.c` | New entity types in `R_AddRefEntityToScene`. |
| `code/renderervk/tr_surface.c` | q3mme surface functions. |
| `code/renderervk/tr_main.c` | New entity types in `R_AddRefEntityToScene`. |
| `code/qcommon/q_math.c` / `q_shared.h` | `PointToPlane()`. |
| `code/qcommon/cvar_help.c` | Help entries for FX cvars. |

### Build files

- `misc/msvc/cgame.vcxproj`
- `Makefile`

### Runtime content

- `build/openql-windows-x64/baseq3/scripts/*.fx` (user scripts, including `madir.fx`)
- `build/openql-windows-x64/baseq3/pak01.pk3` (gore + FX assets + shipped scripts)
- `build/Release/x64/baseq3/` equivalents

Only `pak00.pk3`, `pak01.pk3`, and `iobin.pk3` are shipped. `pak-gore.pk3`,
`pak-fx.pk3`, and `pak-fx-assets.pk3` were removed. `pak01` is
`ENGINE_CONTENT_PAKNAME`, so it is not included in the pure-server checksum
list; this is why the local assets load without an `Unpure client` kick.
`madir.fx` is intentionally not packed.

---

## 6. Renderer entity types

Added to `refEntityType_t` after `RT_PORTALSURFACE`:

```c
RT_SPRITE_FIXED,      /* 8 */
RT_SPARK,             /* 9 */
RT_BEAM_Q3MME,        /* 10 */
RT_RAIL_RINGS_Q3MME,  /* 11 */
```

Existing values remain:

```text
RT_MODEL 0
RT_POLY 1
RT_SPRITE 2
RT_BEAM 3
RT_RAIL_CORE 4
RT_RAIL_RINGS 5
RT_LIGHTNING 6
RT_PORTALSURFACE 7
```

Ported functions (all three renderers):

- `RB_SurfaceSpriteFixed`
- `RB_SurfaceSpark`
- `RB_SurfaceBeamQ3mme`
- `RB_SurfaceRailRingsQ3mme`

`DoRailDiscs` was extended with an explicit `spanWidth` argument:

- stock rail rings pass `r_railWidth->integer`
- q3mme rings pass `e->radius`

`RB_AddQuadStampRef` adapts byte `shaderRGBA` to each renderer's expected color type.

`RT_MODEL_FX_DIR/ANGLES/AXIS` are still aliases to `RT_MODEL`. The cgame computes the model axis in `CG_FX_Model`; the renderer does not have separate model-FX types. This may be fine, but it is not a literal Wolfcam renderer port.

---

## 7. Event / weapon hooks

Implemented:

- `EV_GIB_PLAYER` -> `CG_FX_GibPlayer` when `EffectScripts.gibbed` is non-empty; skips default gibs.
  Without a `gibbed` script, `cg_gore 1|2` (and `cg_blood 1`) hands the gib to
  `CG_GoreGibPlayer` (stock Q3 parts plus extras, or a full replacement of electro gibs) (cg_effects.c, C local entities, not .fx): blood spray/mist/drops with marks,
  tumbling chunks, an eye with its nerve. Assets come from `code/tools/gen_gore_assets.py`.
  `goretest [cause] [count] [metal] [dist]` spawns it in front of the view (demo or sv_cheats).
- `EV_THAW_PLAYER` -> `thawed`.
- `EV_JUMP_PAD` -> `jumpPad`.
- `EV_PLAYER_TELEPORT_IN/OUT`.
- `EV_AWARD` -> player medal scripts / `headShot`.
- Weapon fire (`CG_FireWeapon`).
- Muzzle flash (`CG_AddPlayerWeapon`).
- Bullet flesh impacts (`CG_Bullet`).
- Wall impacts (`CG_MissileHitWall`).
- Flesh impacts (`CG_MissileHitPlayer`).
- Projectile + missile trails (`CG_Missile`).
- Rail trail (`CG_RailTrail`).
- Lightning beam (`CG_LightningBolt`).
- Grapple trail (`CG_GrappleTrail`).
- Water bubbles (`CG_BubbleTrail`).
- Player legs/torso/head trails (`CG_Player`).
- Player flight/haste (`CG_Player`).
- Player quad (`CG_PlayerPowerups`).

Not hooked / missing:

- `playerTalk`
- `playerConnection`
- `playerImpressive`
- `playerExcellent`
- `playerHolyshit`
- `playerFriend`
- `playerDefend`
- `playerAssist`
- `playerCapture`
- Possibly other QL-specific reward/chat events with no equivalent in this cgame.

Why: this cgame's reward/chat structure differs from Wolfcam's. These effects load but will not auto-trigger.

---

## 8. Script-variable and beam/ring semantics

Important distinction:

- `ScriptVars.dir` is used by the q3mme beam as a **direction vector whose length encodes width**.
- `ScriptVars.end` is an absolute endpoint in some call paths.
- `CG_FX_RunRailScript` sets:
  - `ScriptVars.origin = start`
  - `ScriptVars.end = end`
  - `ScriptVars.dir = end - start` **without normalizing**, so the q3mme beam gets the correct width.
- The script itself normalizes `dir` later for helix rings.

Current `CG_FX_Beam` (q3mme mode):

```c
re->reType = RT_BEAM_Q3MME;
re->origin = ScriptVars.origin;
re->oldorigin = ScriptVars.dir;   /* direction/width, NOT absolute endpoint */
```

Current `CG_FX_Rings` (q3mme mode):

```c
re->reType = RT_RAIL_RINGS_Q3MME;
re->origin = ScriptVars.origin;
re->oldorigin = ScriptVars.dir;
re->radius = ScriptVars.size;
re->rotation = ScriptVars.width;
```

If the rail looks wrong, verify these are what the renderer receives. `FX submit` logs include type, radius, origin, and oldorigin.

---

## 9. Local entities - the core incomplete area

### Current implementation

`CG_AddLocalEntities()` in `cg_localents.c` has a fast path:

```c
if (le->fxType) {
    CG_FX_UpdatePhysics(le);

    if (le->emitterScript && interval elapsed) {
        ScriptVars = le->sv;
        ScriptVars.lerp = ...;
        EmitterScript = qtrue;
        PlainScript = qtrue;
        CG_RunQ3mmeScript(le->emitterScript, NULL);
        EmitterScript = qfalse;
        PlainScript = qfalse;
        le->sv = ScriptVars;
        le->lastRunTime = cg.time;
    }

    ... light/sound/loop ...
    if (le->refEntity.reType || le->refEntity.hModel) {
        ... update origin ...
        trap_R_AddRefEntityToScene(&le->refEntity);
    }
    continue;
}
```

`CG_FX_UpdatePhysics()` currently implements:

- `deltaTime = (cg.time - le->trTimef) * 0.001`
- `newOrigin = le->pos.trBase + velocity * deltaTime`
- gravity / `moveGravity`
- `moveBounce` trace + reflection
- bounce damping (`moveBounce2`)
- impact origin/direction
- distance accumulation
- updates `le->sv.origin`, `le->refEntity.origin`, `le->pos.trBase`, `le->trTimef`

Limitations:

- No model tumble/spin axis update.
- No `sink` implementation, despite checking `hasSink`.
- No external forces.
- No `CG_GetStoredScriptVarsFromLE` fidelity for all Wolfcam fields.
- `CG_Trace(..., -1, MASK_SOLID)` is a simplification.
- Does not run distance/impact/loop sub-scripts the way Wolfcam does.
- Does not update scale/alpha/color from `ScriptVars` each frame.
- Does not implement Wolfcam's `DistanceScript`, `ScriptJustParsing`, `PlainScript` state machine.
- Does not add with `R_AddRefEntityPtrToScene` or q3mme culling ratio.
- Sprites/rings that need emitter-script-driven position changes may remain static or be placed incorrectly.

This is why gibs can render but behave wrong, and why the rail rings can look wrong.

### Wolfcam reference

`C:\Users\stupi\Documents\Repos\wolfcamql-master\code\cgame\cg_localents.c`

Important functions/lines:

- `CG_Add_FX_Emitted()` - starts around line 2042
- movement/trace/bounce - roughly lines 2290-2440
- emitter script run - lines 2440-2470
- fade/scale/render - after 2470
- `CG_Add_FX_Emitted_Light()` - ~2712
- `CG_Add_FX_Emitted_Sound()` - ~2743
- `CG_Add_FX_Emitted_LoopSound()` - ~2771
- switch dispatch in `CG_AddLocalEntities()` - ~2931

Other Wolfcam helpers:

- `CG_GetStoredScriptVarsFromLE`
- `CG_CopyStoredScriptVarsToLE`
- `CG_AddRefEntityFX` / `R_AddRefEntityPtrToScene`
- `CG_CopyPositionDataToCent` / `CG_CopyPositionDataToScript`
- `CG_UpdatePositionData`

The next agent should port `CG_Add_FX_Emitted()` nearly verbatim, adapting:

- `cg.ftime` -> `cg.time`
- `cg.freecam` -> `cgs.freecam`
- `cg.paused` -> `cg_paused.integer`
- `R_AddRefEntityPtrToScene` -> `CG_AddRefEntityFX`
- `Lock_EntList` / `Unlock_EntList` -> no-op
- `IsFxModel` -> `reType == RT_MODEL`
- `MAX_FX_EXTERNAL_FORCES` / external forces if not needed
- `le->refEntity` / `le->sv` fields that already exist

Do not keep approximating this function. It is the difference between "entities exist" and "the .fx script looks like Wolfcam."

---

## 10. Known bugs / failure modes

### 10.1 Gibs render but freeze

Cause chain:

1. Staged cgame was stale, so physics was not loaded.
2. After staging, basic physics exists but is not a full port.
3. `RT_MODEL` is enum **0**. The old render condition `if (le->refEntity.reType)` skipped all models. Fixed to:

```c
if (le->refEntity.reType || le->refEntity.hModel)
```

4. Model entities have `model=116..125` in logs, `reType=0`, `hModel` nonzero.
5. If they still freeze, inspect `FX LE pre` positions over time. If `origin` is constant and `trTimef` is updating, physics is not being called or velocity is zero. If `trTimef` is zero, the helper returns once to initialize it.

### 10.2 No blood / no gib trails

The `player/gibbed` script uses:

```text
distance 10 {
    clear velocity
    velocity2 -10
    ...
    emitter 2 {
        moveGravity 0
        alphaFade 0
        rotate rotate + 10*lerp
        size 10 + 12*lerp
        sprite
    }
}
```

The distance sub-script lifecycle is not implemented. Body-part models appear, but blood sprites from `distance`/`impact` are not emitted. q3mme renderer types alone do not fix this.

### 10.3 Rail still wrong

Likely causes, in order:

1. Local-entity emitter state machine is incomplete (see section 9). Rings are created but their per-emitter `origin`/offset updates and `rotatearound`/`addScale` application may not match Wolfcam.
2. `CG_FX_Rings` / `CG_FX_Beam` are created during the emitter block with `emitterScript` attached. When localents runs the emitter script with `EmitterScript = qtrue`, all `CG_FX_*` functions early-return. Wolfcam handles this with additional state/flags; our simplified loop does not.
3. Verify `ScriptVars.dir` length and whether the script normalized it before `Beam` vs before `rings`.
4. Verify `r_railSegmentLength` (user config was `0` at one point). It does not affect q3mme rings but breaks stock rail rings.
5. Verify `cg_fxDebug` logs show `type=10` beam and `type=11` rings, with meaningful `origin`/`oldorigin`.
6. A screenshot is required to distinguish wrong width, wrong orientation, giant quads, or no helix.

### 10.4 "Nothing changed"

Check staging first. Compare cgame lengths. A stale stage DLL has already caused this once.

### 10.5 Log file not growing

`FS_FOpenFileByMode` returns **0 on success** for `FS_WRITE`/`FS_APPEND`. The log open code originally treated `<= 0` as failure. Fixed by checking the handle, not the return value, and using `FS_APPEND_SYNC`.

`fxdebug.log` is under `fs_homepath/baseq3`; `fxlog` prints the paths.

### 10.6 JIT

`cg_fxCompiled` defaults to `0`. The JIT token array is huge and not validated. Do not enable until script behavior is correct.

---

## FX-55: whiteouts and readability at top quality

Found in the EV-02 showcase (cine preset v5, 2560x1440). Evidence, stills and perf: `/mnt/500ssd/ioquakelive/work/FX-55/`.

- **Dynamic light on models** (`r_dlightModelMax`, renderer, default 2.5). `R_SetupEntityLighting` adds
  `16 r^2 / d^2` per dynamic light with no ceiling: a muzzle light 16 units from the gun gives ~5600, 22 times a
  fully lit texture. GL1 clamps each vertex at 255; GL2 handed the sum to lightall, so with r_hdr and specular
  the lightning gun's prongs burned to a flat white wedge in first person (every LG style, the light is the
  muzzle flash's). Now the dlight sum is untouched up to 255 and rolls off smoothly towards 2.5 times that,
  keeping its colour. 0 restores the old behaviour.
- **Explosion light peak** (`cg_lightFxPeak`, default 1.6, only with `cg_lightFx` and r_hdr). An explosion is a
  body light plus a hot core light, both flat to 0.58 of their radius (lightall's attenuation): next to a BFG or
  grenade blast a wall got body + core + flash, 2.5 to 3 times a lit texture in every channel (the hot colours
  are near white), and the per channel tone mapper burned it white. The sum now rolls off above 1 towards
  `cg_lightFxPeak` (both lights scaled alike, hue and balance kept). The FX-52 BFG dome light is left out when
  `cg_lightFx` lights the BFG (`CG_LightFxLightsImpact`), so the two do not stack.
- **Lumen Beam** (`cg_lightningStyle 20`): on our own beam the pulses' world lights grow in over the first 200
  units (colour too), so the floor under the gun is not lit white at point blank.
- **Plasma pop ring** (`plasma_fp.glsl`, styles 3/4/5/7): the impact pop spread to 5 radii and glowed for the
  whole pop; a stream of hits on a player (one per 100 ms) kept a wide faint ring round them, seconds of it in
  slow motion, and its push still bent the image at the edge of the quad (a thin circle). Now it spreads to 2.6
  radii, its glow dies in the first half of the pop, and push and glow fall to zero by 6 radii (the quad's edge
  is 6.5). Mercury (6) has no pop and was never affected.
- **Dead bodies** (`cg_deadBodyFade`, ms, default 0 = stock). `cg_deadBodyDarken` (stock, on) turns a body
  `cg_deadBodyColor` on the frame of the kill, so in a video the bright forced enemy skin drops to grey the
  moment the victim is hit. With N > 0 a body keeps its colours for N/3 and fades to the dead colour by N,
  timed from the death animation (stable over seeks); bodies already lying dead and body queue copies stay
  dark. The cine preset should set 1500.
- **Gauntlet styles on bodies**: see `cg_gauntletWorldScale` above.

## FX-58: edge chips over the sky, and the audit that catches it

Bug (live, CA, `r_edgeChip 1`): large streaked or smeared patches where the sky should be. Cause: the FX-43 inner
hulls (`r_edgeChipSafety 1`) were built in every solid brush near a chipped stretch, sky brushes included. The sky is
drawn at infinity, so nothing at a sky side hides what is inside the brush: the hull, 0.25 units in, covered the
sky, drawn with a neighbouring wall's surface whose texture was projected straight onto hull sides across its
plane (one texel row smeared along them: the streaks).

Fix (`tr_edgechip.c`, `EC_BrushLook`/`EC_HullOk`): a brush gets a hull only when its sides hide it (no sky side,
nothing seen through: blended, alpha tested, portal, translucent; a brush of nodraw sides only when none of its
sides is open to the map). A stretch on a brush that cannot hold a hull, or on one of its planes, stays plain.
The other safety nets had the same fault (found by the audit below): a V under the edge of a brush thinner than
the V stood in the open, a sunk face could sit in a brush with a sky side. Every net and hull triangle is now kept
only when its corners and centre are each inside a brush that can hide it (`EC_NetTriHidden`, 0.1 unit slack).
Hull sides and Vs are textured after turning them onto their surface's plane, from one triangle of the surface
(`EC_HullSample`), so their mapping is an undistorted copy of the face's, never degenerate.

**Audit** (`r_edgeChipDebug 16`, latched, load time): every triangle the chips added or rebuilt (cut faces,
chamfers, sunk faces, Vs, hulls) is checked for
- `uv` (chamfers, Vs, hulls): texture scale stretched or squeezed more than 3x against its surface's own over
  more than 16 units (a chamfer's few projected units do not count);
- `outside` (all but cut faces): its centre in no solid brush (0.1 unit tolerance), i.e. past the brush it came from;
- `unhidden` (all but cut faces): its centre only in brushes that cannot hide it (sky, see-through, exposed nodraw).

Cut faces are pieces of the map's own faces in place, sunk faces copies of them with their texture: what they
could flag is the map's own (faces of nonsolid brushes, unevenly mapped surfaces), so they are left out of `uv`,
and cut faces out of `outside`. It prints `edgechip audit: <map>: N triangles checked; uv U, outside O, unhidden H | ...` (per kind), plus the
first 24 offenders with their position and shader. `r_edgeChipDebug 48` (16 + 32) builds the hulls and safety
nets as before FX-58, so the audit can be checked to still find them. Regression run over Quake Live's CA and duel pools:

    python3 /mnt/4TB/ioquakelive-videos/tools/edgechip_audit.py --game <game dir> --home <home> --out <dir>/after.json
    python3 /mnt/4TB/ioquakelive-videos/tools/edgechip_audit.py ... --debug 48 --out <dir>/before.json

A good build reports 0 on every count, every map. Results and stills: `/mnt/500ssd/ioquakelive/work/FX-58/`.

## 11. Debugging

### Cvars / commands

```text
cg_fxDebug 0   off
cg_fxDebug 1   load summary + script runs
cg_fxDebug 2   allocations + direct ref entity submissions
cg_fxDebug 3   per-local-entity per-frame logs (huge, tens of MB)
cg_fxCompiled 0 interpreter (safe)
cg_fxCompiled 1 JIT (untested)
cg_fxfile "scripts/madir.fx"
```

Commands:

```text
fxload [path]
fxlist
fxlog
clearfx
fxmath <expr>
runfx <effect/name>
```

`fxload` opens a fresh `fxdebug.log` and writes the load summary.

### Useful log lines

```text
FX: loaded '...': N named effect(s)
FX effect[0]: ...
FX: gibbed=1 railTrail=1 ...
FX: rail script start=... end=...
FX: alloc localEntity ...
FX beam LE ... reType=10 ...
FX LE pre ... fxType=1 reType=0 model=116 ...
FX submit ... type=10 renderfx=0 shader=... radius=... origin=... old=...
FX LE freed by lifetime ...
```

### Finding the log

```powershell
Get-ChildItem C:\Users\stupi -Recurse -File -Filter fxdebug.log
```

Expected location:

`build\openql-windows-x64\baseq3\fxdebug.log`

or `%APPDATA%\quakelive\baseq3\fxdebug.log`.

---

## 12. Assets and licensing

### Gore in pak01

The repository owner explicitly confirmed redistribution rights for the gore
assets. `content/optional/gore/dlc_gibs` and its shader were moved into:

- `content/pak01/dlc_gibs/`
- `content/pak01/scripts/custom_fx.shader`

`pak01.pk3` is now the single shipped pak containing the gore assets. The
separate `pak-gore.pk3` was removed. `cg_useQ3gibs 1` remains the default, and
the cgame detects the pack via `dlc_gibs/skull.md3`.

### q3mme compatibility assets

The q3mme compatibility assets are also folded into `pak01.pk3`:

- `models/gibsq3/*.md3` aliases for q3mme scripts
- `q3gibs`, `q3bloodMark`, `q3bloodTrail` shaders
- extra textures and `sound/player` files used by the tested `.fx` scripts
- `scripts/example.fx`, `scripts/flesh.fx`, `scripts/q3mme.fx`

`madir.fx` is a user script and is not part of the repository. It references
Wolfcam paths:

- `models/gibsq3/*.md3`
- `q3bloodMark`
- `q3bloodTrail`
- `sound/player/gibsplt1.wav`
- `sound/player/gibimp*.wav`

The assets are in `pak01`, but the visual result is still not
Wolfcam-identical.

---

## 13. Recommended next steps, in order

1. **Verify the staged cgame is current.**
   - Expected: `1,479,168` bytes.
   - Confirm the game process is not loading an old DLL.

2. **Port `CG_Add_FX_Emitted()` fully from Wolfcam.**
   - Replace the simplified FX branch in `cg_localents.c`.
   - Port light/sound/loop variants.
   - Port the `DistanceScript` / `ScriptJustParsing` / `PlainScript` state machine.
   - Preserve `le->sv`, `le->pos`, `trTimef`, `lastRunTime`, `startTime/endTime`, `lifeRate`.
   - Update model axis/tumble and scale/fade/color from `ScriptVars`.
   - This is the highest-value fix for rail, gibs, blood, and trails.

3. **Port the missing script-variable copy fields.**
   - `CG_GetStoredScriptVarsFromLE` / `CG_CopyStoredScriptVarsToLE` currently have large `#if 0` blocks.
   - Ensure all movement/rotation/alpha/size/distance fields survive between the LE and `ScriptVars`.

4. **Fix rail geometry after localents is correct.**
   - Compare `CG_FX_Beam`/`CG_FX_Rings` against Wolfcam exactly.
   - Check `ScriptVars.dir` length at the moment `Beam` and `rings` execute.
   - Check `rotatearound`, `perpendicular`, `add`, `addScale`, `parentOrigin`.
   - Validate `RT_BEAM_Q3MME` width (`|oldorigin| * 0.5`) and `RT_RAIL_RINGS_Q3MME` (`rotation`, `radius`).
   - Test with `r_railSegmentLength 32`.

5. **Port `distance` / `impact` / `death` sub-scripts.**
   - Required for blood, gib trails, wall marks, and many q3mme effects.

6. **Hook the remaining player script slots** if exact Wolfcam behavior is required:
   - talk, connection, impressive, excellent, holyshit, friend, defend, assist, capture.
   - These need cgame reward/chat integration.

7. **Optimize/fix JIT only after interpreter behavior is correct.**

8. **Add a regression test script** that verifies:
   - load summary
   - rail beam/rings submissions
   - gib model allocation + movement over multiple frames
   - distance blood sprites

---

## 14. Rules / constraints

From `AGENTS.md`:

- **Do not launch the game.** Build and inspect; ask the user to test.
- **Never terminate a user process.**
- **Do not commit or push unless explicitly asked.**
- **Do not bundle proprietary assets.**
- `build/` is generated and git-ignored.

`AGENTS.md` itself is git-ignored.

No commits have been made for this FX work. The working tree contains uncommitted source changes.

---

## 15. Honest assessment

The port currently has:

- a working `.fx` loader/parser
- a working interpreter entry point
- real q3mme renderer entity types in all three renderers
- many event/weapon hooks
- basic FX local-entity movement/bounce
- asset aliases for the user's `madir.fx`

It does **not** yet have a faithful Wolfcam local-entity/emitter lifecycle. That is where the remaining visual differences and missing blood/physics behavior come from. Porting `CG_Add_FX_Emitted()` exactly is the correct next move; further renderer or hook tweaks will not compensate for it.
