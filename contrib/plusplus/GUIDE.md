# ioQuakeLive ++ | Build and settings guide

This build adds selected PlusPlus 5.0.1 features to Splicho’s ioQuakeLive 2.2.41. The optional presets illustrate different frame caps. Sustainable frame rates depend on hardware, scene complexity and renderer.

## First run

Open **Settings → ++** or enter `ui_plusplus` in the console. Use the Category selector for **Performance**, **Network**, **Players** and **Map & beam**. The existing **Sound**, **HUD**, **Crosshair**, **Team** and **Input** tabs contain the controls they share with ioQuakeLive.

Save a snapshot of your settings before testing the full preset. In the console, run

```text
writeconfig before-2000.cfg
exec pp-2000-full.cfg
```

Run `vid_restart` once if the console says video changes are pending. The full preset selects client-side QC, green fullbright Keel, a black custom lightning beam, fullscreen, vertex lighting and a 2000 FPS cap. It leaves hitbox display and port comparison off. It preserves your sensitivity, DPI, key bindings, crosshair selection and master volume. If you prefer an imported sound, choose it **after** running the preset, which sets `cg_hitBeep 6` each time. To restore the snapshot, run `exec before-2000.cfg` and restart video if needed.

| Console command | When to use it |
|---|---|
| `exec pp-test.cfg` | Turn on optimizations and Exact timing while keeping your FPS cap and renderer. |
| `exec pp-qc.cfg` | Choose client-side QC Pitch Down, 100% hit volume and 500 ms stacking. |
| `exec pp-720.cfg`, `exec pp-1000.cfg`, `exec pp-2000.cfg` | Compare caps with the same Paced settings and client-side QC. |
| `exec pp-2000-full.cfg` | Apply the complete graphics, HUD, network, sound and performance settings. |
| `exec pp-baseline.cfg` | Disable ++ timing and optimization switches for comparison at the same cap. This leaves cosmetic settings alone. |

## Multiplayer cosmetics

During a match, press Escape and open Settings. Under **Sound → Hit Feedback**, pick **Client side** and select a **++** tone. Under **Crosshair → ++ Crosshair**, choose a **++** design. Under **HUD → HUD Font**, choose Barlow, Barlow Bold or Liberation Sans. Changes take effect immediately. Clear **Search Hit Beeps** if you left a filter active.

For a short percussive sound and an outlined diamond, enter these commands in the game console after any FPS preset.

```text
pp_hitMode 2
pp_hitVolume 100
cg_hitBeep 1036
pp_cross gfx/pp/diamond.tga
pp_crossSize 19
```

The 20 synthesized tones and 28 geometric crosshairs come with this client. They are original designs. The three HUD font choices use files already distributed with ioQuakeLive. No optional pack or change to server settings is required for these choices. The standard QC pitch-down style is still `cg_hitBeep 6`. Use `pp_cross ""` for your Classic or Custom crosshair and `pp_font ""` for the game font.

### What happens to an imported selection

A pure server controls which optional packages can be used. The menu lists imports visible to the game in that session. Missing imported sounds temporarily use QC pitch-down. An unavailable crosshair with a matching name such as Diamond uses the built-in design. Other missing images use the configured Classic or Custom crosshair. Missing fonts use the game font. The menu identifies the fallback. The client retains the saved selection and uses it again when it becomes available, unless you choose another option.

For the exact original files on a server you administer, use its supported package approval workflow with an identical permitted archive on the client and server. The importer prints a SHA-256 for comparing archives. Omitting `--fonts` avoids tying a shared sound and crosshair pack to one machine’s installed fonts. Only share files you have permission to distribute. The checksum comparison is a packaging check. The server still has to approve the archive. A player cannot enable a rejected pack from the console.

## Sound and hit feedback

Under **Settings → Sound → Hit Feedback**, set **Hit Beep Timing** to **Client side**, **Hit Volume** to **100%**, then choose **Hit Beep Style**. Type part of a name under **Search Hit Beeps** and press Enter. Clear the field to show everything. Searching preserves the IDs. Changing the selection previews the sound.

| `cg_hitBeep` | Style |
|---|---|
| 0 | Off |
| 1, 2, 3 | Single pitch, ascending, descending |
| 4, 5 | OSP pitch down, up |
| 6, 7 | QC pitch down, up |
| 8, 9, 10 | QC-2 pitch down, up, single pitch |
| 11–1034 | Imported files in alphabetical order under `pp/sounds/`. The full 5.0.1 pack goes through 616. |
| 1035–1039 | Pulse, 808 Perc, Click, Tick, Snap |
| 1040–1044 | Clave, Rim, Woodblock, Pop, Bubble |
| 1045–1049 | Retro, Coin, Zap, Blip, Ping |
| 1050–1054 | Bright Bell, Glass, Chime, Metal, Thud |

The client and settings menu use the same list. Changing the imported files may change their numbers. The native tone numbers stay fixed. In the original 606-file pack, `cg_hitBeep 19` selects 8bit1. The pack also includes two deliberately silent files, none and null. Choose 0 for reliable silence across all servers.

| `pp_hitMode` | Behavior |
|---|---|
| 0 Game | Uses the game’s original hit timing. Native ++ tones and imported sounds play on confirmation. |
| 1 Exact | Uses a visible trace while calibrating, then checks recent snapshots. It may wait for the next snapshot. |
| 2 Client side | Gives immediate local feedback for lightning and rail. Local predictions can be wrong. Unpredicted hits can still play on confirmation. |
| 3 Server | Waits for confirmation. Useful for comparing delay and local predictions. |

Quiet imported cues receive a level adjustment once when loaded. The client looks at the loudest 50 ms, limits the boost to about 24 dB and reduces gain around sharp peaks. It applies the same selected volume to successive hits. The original files stay unchanged. Begin with `pp_hitVolume 100`. Try 125 if a short click still sounds quiet. Zero mutes and 200 is the maximum. Previews follow the same slider. Styles 1–10 with Game timing use their original gain. Master and kill-beep volume remain separate.

Use `cg_stackHitSounds 1` and `cg_stackHitSoundsTimeout 500` to combine rapid hits for the damage pitches of styles 4–9. A single imported WAV keeps its own pitch. The full preset selects `cg_killBeep 16` and leaves all seven mute switches off. They cover pain and death, steps, jumps, landings, your LG, other players’ LG and the LG hum.

## Performance at 2000 FPS

A frame has 500 microseconds at this cap. Begin with `com_maxfps 2000`, `pp_pacing 2`, `com_busyWait 1`, `r_swapInterval 0`, `r_smp 0` and `r_lowLatency 2`. Busy waiting can fully occupy one CPU core. Low latency 2 requests boost where supported. Use your launcher or taskset for CPU affinity.

| `pp_pacing` | Behavior |
|---|---|
| 0 Stock | Uses the original limiter through 1000 FPS and the grid above 1000. |
| 1 Grid only | Schedules frame starts and submits finished frames immediately. Compare this with Paced at 2000. |
| 2 Paced | Holds early frames for steadier presentation. Above 1000 it estimates work from the 99th percentile plus 100 µs. |
| 3 Late input | Starts closer to presentation. `pp_percentile 95` and `pp_marginUs 32` set the work estimate and extra headroom for this mode. |

The FPS field accepts 1–8000. Zero uncaps rendering. Keep the following switches on for the first comparison.

| Option | Setting | Purpose |
|---|---|---|
| Cache movement | `pp_predict 1` | Reuse eligible movement prediction work. |
| Batch mouse motion | `pp_mouseBatch 1` | Combine adjacent motion events, useful with an 8000 Hz mouse. |
| Cache HUD | `pp_hudCache 1` | Reuse unchanged HUD drawing. |
| Reuse shadows | `pp_shadowCache 1` | Reuse eligible player shadow calculations. |
| Fast beam traces | `pp_fastTrace 1` | Skip entities outside eligible trace paths. |
| Defer Steam callbacks | `pp_deferSteam 1` | Move Steam callbacks to the end of the frame. |
| Reuse mesh poses | `pp_meshCache 1` | Reuse interpolated vertices for matching poses. |
| Vector shading | `pp_simd 1` | Use SSE2 on supported Vulkan and OpenGL 1 paths. OpenGL 2 uses GPU shaders. |
| Capture quick taps | `pp_taps 1` | Carry very short movement inputs into the next command. |

Under **HUD → Draw FPS**, `cg_drawFPS` has five choices. Use 0 for Off, 1 for FPS, 2 for frame time with FPS, 3 for FPS with 1% and 0.1% lows, and 4 for all fields including the worst frame time. Let the history fill for 10 seconds, then repeat a 60-second route at each setting. Compare modes 2 and 1 at the same cap. If 2000 regularly misses the deadline, try 1000. Leave `pp_profiler 0` unless collecting timing summaries in `baseq3/plusplus.log`.

## HUD, crosshairs and input

- **HUD → HUD Font** lists three built-in font choices and available imported TrueType fonts. Select **Game** or use `pp_font ""` to restore the native font. The importer skips symbol-only fonts such as Standard Symbols PS. If an older pack contains an unsupported font, the renderer falls back to Game. If the renderer reports no room for more fonts after trying many choices, run `vid_restart`.
- **HUD → Fight Accuracy** uses `pp_accuracy 0` for Off, 1 for client, 2 for server and 3 for both. It covers recent lightning and rail exchanges. `pp_hideName 1` briefly hides names after firing. Start with 0.
- **Crosshair → ++ Crosshair** lists 28 built-in designs and another 74 images when the complete pack is available. **Game** keeps your Classic or Custom design. Test `pp_cross gfx/pp/bigplus.tga`, `pp_crossSize 24` and `pp_crossOwn 1`. Size runs from 1 to 200. Set Use Image Colors to Off to use the game tint. `pp_cross ""` restores the game design.
- **Input → DPI for calculator** should match your physical mouse DPI. Changing `pp_dpi` only updates the calculation. Editing **cm per 360** changes sensitivity. Leave Mouse DPI (`m_cpi`) at its current value unless you intend to change the engine’s scaling.

## Network, players and map

| Page | Recommended starting point | What it controls |
|---|---|---|
| ++ → Network | `cl_timeNudge 0`, `cl_autoTimeNudge 0`, `cl_packetdup 2` | Standard timing with duplicate command history. Manual nudge spans −20 to 0 ms. |
| ++ → Network → Local UDP port | `pp_portCheck 0` | Off by default. 1 Measure only compares ports on an eligible connected IPv4 server. 2 Try and verify can interrupt play. The client reverts an unconfirmed change. Avoid experimenting during a match. |
| Team | `cg_forceEnemyModel keel`, `cg_forceEnemySkin fb`, `cg_fullbright 0` | Choose an enemy model, including Santa, and a skin independently. Skin choices include Bright, Sport and Fullbright. A specific skin clears the older global override. |
| ++ → Players | `cg_deferPlayers 0`, `pp_material 0` | Load models immediately. Materials are Game, Shaded, Flat and Two-tone (0–3). |
| ++ → Players | `pp_shade 65`, `pp_parts 0`, `pp_modelColor 0x38FF39FF`, `pp_outlineWidth 0` | Start with one green tint and preset outline width. Separate colors uses the Team head, upper and lower colors. |
| ++ → Players → Hitbox display | `pp_box 0` | 1 Box, 2 Corners, 3 Cylinder, 4 Glass and 5 Floor. Available in local matches, multiplayer and demos. These guides are depth tested and only change the drawing. Follow the server’s rules. |
| ++ → Players → Hitbox display | `pp_boxColor 0xFFFFFFFF`, `pp_boxAlpha 60`, `pp_boxTurn 0`, `pp_boxLine 1`, `pp_boxWidth 100`, `pp_boxHeight 100` | White at 60% opacity, fixed orientation, standard width and height. |
| ++ → Map & beam | `pp_map 0`, `pp_wallColor 0x001E28FF`, `r_fastSky 1`, `r_fastSkyColor 0x000000` | Keep textured walls and a black simplified sky. Enable Solid walls to use the wall color. |
| ++ → Map & beam | `pp_fog 0`, `pp_fogColor 0x8C96A0FF`, `pp_fogDensity 30` | Enable Custom fog for distance haze. Use Apply map changes to reload materials and lighting. |
| ++ → Map & beam | `pp_beam 4`, `pp_beamWidth 2`, `pp_beamOpacity 100` | Beam modes are Game, Off, Wide, Thin and Custom (0–4). The preset uses black. Try `pp_beamColor 0x66CCFFFF` for contrast. Leave `pp_hideBeams` and `pp_hideLG` at 0. |

Opening Settings in a solo match can pause the local server. The client now keeps the connection alive during that pause. Escape dismisses an open popup first. Closing Settings while in a match returns to the pause menu.

## Build and launch

For the combined Linux build, run `JOBS=6 make ioql-test` from the source root. Copy the complete `build/ioql-release/ioquakelive` directory to a writable location and add your own `baseq3/pak00.pk3`. Use `./ioql --settings` in the copied directory, then `./ioql` to launch. See the Linux guide for dependencies and setup. Windows uses the standard standalone build in the top-level README.

The source tree contains the generated tones and crosshairs as well as `contrib/plusplus/make_tones.py` and `contrib/plusplus/make_reticles.py`. A normal build uses the checked-in files. The Linux test suite creates temporary media to exercise package filtering.

## Optional media

Use `python3 contrib/plusplus/import_media.py --help` in the source tree for the optional importer. It requires FFmpeg for audio conversion. Place the resulting `zz-pp-media.pk3` in the copied game's `baseq3` directory and restart the client. Keep personal media separate from source releases.
