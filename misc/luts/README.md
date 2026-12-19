# Colour looks (3D LUTs) for the film look

A LUT ("lookup table") is a colour grade in a file: every colour that goes in
comes out as another colour. It is how films and games get a consistent look,
and it is how you can take a grade you made in DaVinci Resolve or Photoshop
into the game.

LUTs only work with the **OpenGL 2** renderer and the **film look** turned on.

## Using one

In the menu: *Settings > Video > Film Look*, set *Enabled* to *Always* (or
*Demos Only* to keep it for demo videos), then pick a *Color Look (LUT)* and
a *Look Strength*. The first time you enable the film look, apply the video
settings once. Changing the look or the strength later takes effect at once.

From the console:

| cvar                | default | meaning |
|---------------------|---------|---------|
| `r_film`            | `0`     | 0 off, 1 always, 2 only while a demo plays. The LUT is part of the film look. |
| `r_filmLut`         | (empty) | The LUT. A bare name (`quake`) loads `luts/quake.cube` (or `.png`/`.tga`); a path with a `/` (`mylooks/night.cube`) loads that file. Empty: no LUT. |
| `r_filmLutStrength` | `1`     | 0 to 1: how much of the look to blend in. |
| `r_filmLutPerMap`   | `1`     | When a map has its own `luts/maps/<mapname>.cube` (or `.png`), use it instead of `r_filmLut` on that map. |
| `filmLutReload`     | command | Read the current LUT file again (after you change it on disk). |

Shipped looks (in `pak01.pk3`, folder `luts/`):

| name            | look |
|-----------------|------|
| `filmic`        | Subtle film: gentle S curve, soft highlights, a little warmth. A safe default. |
| `quake`         | Tuned for Quake Live maps: richer rust and brown, cooler grey stone, more depth. |
| `natural`       | Photographic: neutral balance, gentle filmic toe and shoulder, highlights that lose colour near white (like ACES), the most saturated colours eased a little. Only scales colours or moves them towards their grey, so no hue shifts (skin and blood keep theirs). |
| `teal_orange`   | Blockbuster: warm skin, fire and rust; teal shadows and walls. |
| `steel`         | Cold blue steel: cool, less colour, firm contrast. |
| `golden`        | Warm golden hour: amber highlights, soft contrast. |
| `bleach_bypass` | Silvery, high contrast, little colour. |
| `gritty`        | Half the colour, hard mid tones, matte blacks. |
| `punchy`        | Deep blacks and vivid colour. |
| `neutral`       | No change at all (for testing). |

Your own LUTs go in a `luts/` folder inside the `baseq3/` folder that holds
your `qzconfig.cfg` (your game home), or inside any pk3 under `luts/`. Set `r_filmLut` to the file name without
`.cube`.

**Per map looks:** put a LUT at `luts/maps/<mapname>.cube`, where `<mapname>`
is the map's file name (`campgrounds`, `deadandgone`, ...). With
`r_filmLutPerMap 1` it replaces the global look on that map only, so you can
keep one look everywhere and fix the maps that need it.

### What the LUT sees

The LUT is applied to the picture exactly as it reaches your screen
(brightness, overbright and `r_contrast` included), so a LUT made from a
screenshot or a recorded video gives the same result in the game. Inside the
film look it runs after the Contrast, Saturation and Split Toning sliders and
before Vignette and Film Grain (so the look does not tint the vignette or
stretch the grain). With a LUT you usually want those three sliders at
neutral: Contrast 0, Saturation 1, Split Toning 0. The bloom glow is added
after the film look, so it is not graded.

Supported files:

* `.cube` (Adobe / DaVinci Resolve), 3D with `LUT_3D_SIZE` 2 to 65 (17, 33
  and 65 are the usual sizes), and 1D curves. `DOMAIN_MIN/MAX` are honoured.
* HALD images (PNG or TGA): level 2 to 8, e.g. 512 x 512 for level 8.
* Strip images: N*N wide and N high (e.g. 1024 x 32), one N x N square per
  blue step, as Unreal Engine uses.

## Making your own

### Way 1: DaVinci Resolve (free) or Photoshop

1. Take a screenshot in the game with the look you want to change, but with
   no LUT (`r_filmLut ""`), and grain and vignette off (`r_filmGrain 0;
   r_filmVignette 0`). `screenshotPNG` saves it to `baseq3/screenshots/`.
   A clip recorded with the `video` command works too.
2. **Resolve:** import the screenshot or clip, grade it on the Color page, then
   right click the clip thumbnail > *Generate LUT* > *33 Point Cube*.
   **Photoshop:** grade with adjustment layers only (Curves, Hue/Saturation,
   Color Balance, Selective Color ...; no filters or masks), then *File >
   Export > Color Lookup Tables...*, tick *CUBE*, quality 33 or 64.
3. Copy the `.cube` file to `baseq3/luts/` and set `r_filmLut` to its name.

### Way 2: any photo editor (GIMP, Krita, Affinity, Lightroom, phone apps)

This is the "HALD" trick: grade a special picture of every colour along with
your screenshot, and that picture becomes the LUT.

```sh
python3 misc/luts/make_luts.py hald identity.png          # 512x512, level 8
```

1. Open your screenshot (taken as in Way 1) in the editor.
2. Grade it with **colour adjustments only** (curves, levels, hue, saturation,
   colour balance, white balance, LUT/filter presets that only change colour).
   Anything that looks at neighbouring pixels (blur, sharpen, vignette, noise,
   local contrast, "clarity", masks, healing) will break the LUT.
3. Apply exactly the same adjustments to `identity.png` (most editors can copy
   and paste or save the adjustments as a preset), and save it as PNG with the
   same size. Do not resize, crop, or convert to JPEG.
4. Convert it:

```sh
python3 misc/luts/make_luts.py hald2cube identity_graded.png my_look.cube
```

You can also drop the graded PNG into `baseq3/luts/` and use it directly
(`r_filmLut my_look.png`), but the `.cube` is smaller and more precise.

### Checking a LUT without the game

```sh
python3 misc/luts/make_luts.py preview my_look.cube screenshot.png out.png
```

### Changing the shipped looks

The presets are code in `make_luts.py` (`p_filmic`, `p_quake`, ...), built
from a few simple steps (contrast curve, saturation, white balance, split
toning, hue pulls). Edit one and rebuild them all with:

```sh
python3 misc/luts/make_luts.py presets          # writes content/pak01/luts/*.cube
python3 misc/luts/make_luts.py list             # what each one does
```

`make` packs `content/pak01` into `pak01.pk3`. The script needs only Python 3
and numpy (Pillow is used for non PNG images if it is installed).
