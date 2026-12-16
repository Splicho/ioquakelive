# Local broadcast compositor

During demo playback or while spectating, leave the original `split` off and
run `broadcast status`. It lists the current server time in milliseconds,
the main player, layout, transition, curtain coverage and available player
numbers. Set `cg_drawDemoHUD 0` to hide the demo controls if desired.

| Command | Result |
| --- | --- |
| `broadcast split 5` | Show the main camera on the left and player 5 on the right. |
| `broadcast pip aux` | Keep that second camera in the top right. A player number also works. |
| `broadcast expand aux` | Expand that panel to fill the viewport over 320 ms. Use `main` to keep the main view. |
| `broadcast cut main` | Return to the ordinary view immediately. Accepts a player number or `aux` too. |
| `broadcast wipe 5` | Cover the image with the OpenQL TV logo, switch under full coverage and reveal the new view. Use `main` to return. Each half takes 224 ms. |
| `broadcast move 5` | In a demo, move from the main view to player 5 over 600 ms. Use `move main` to return from a single auxiliary view. A blocked path cancels the move. |
| `broadcast off` | Cancel composition and restore the usual game output. |

All durations use the game clock. Both panels use the same scene time and
area mask. The game keeps its original audio listener. The second view
approximates a player's eyes from the received entity. It cannot supply
missing surroundings, that player's own view model or their private HUD.
Between snapshots it requires matching interpolation samples. If a target
is missing, the current shot continues. Losing an on-screen source restores
the main camera. A seek or leaving spectator mode clears the composition.

This path never selects the legacy split client. No extra snapshots or
visibility data are requested. The renderer interface exposes viewports
but no pair of independently sampleable full-frame images for a crossfade.

## Reproduction

Build the release client. Run the synthetic test using the compile command
at the top of `broadcast_regression.c`. It links the production cgame
objects, substitutes engine syscalls, and fails on unexpected writes,
client commands and audio calls.

For an interactive check, play a local demo with the console open and
check `broadcast status` for the available numbers. The following example
uses player 5 with coverage and player 2 without coverage. Substitute
players from the current interval. Save the block in a local cfg and use
`exec` while the demo runs at normal speed.

```text
broadcast split 5
waitms 650
broadcast pip 5
waitms 800
broadcast expand aux
waitms 460
broadcast wipe 2
waitms 200
broadcast status
broadcast cut main
waitms 480
broadcast wipe 5
waitms 660
broadcast wipe main
waitms 630
broadcast off
```

## Local validation

On Linux, the OpenGL 2 client played a Thunderstruck DM_91 demo from
65.2 to 69.1 seconds in real time. The unavailable wipe kept player 5.
In a fixed-step run the frame at server time 105568 ms showed full
coverage with the new source selected. A separate Campgrounds DM_91
demo from the Quake Live installation lost player 2 after expansion.
The ordinary view resumed and a subsequent wipe to 2 was rejected.
`cg_splitClient` stayed empty. OpenGL 1 also ran the Thunderstruck
sequence. Spectator eligibility, elimination and switching teams were
tested with synthetic snapshots. No live vanilla server or other client
was part of these checks.

### Frame times

Linux release build, NVIDIA RTX 4070, OpenGL 2, SDL offscreen, 1920 × 1080,
`r_finish 1`, `r_swapInterval 0`, `com_maxfps 0`, `cg_drawDemoHUD 0`,
`fixedtime 2`. Each mode used four passes starting at the same Thunderstruck
server time of 102398 ms. After seeking and warming up, collect
`com_speeds 2` frameus intervals for 160 frames (224 for the wipe), dropping
the first interval of each pass. The values measure elapsed frame time
including GPU synchronization and logging, without screenshots. They do
not isolate GPU work or predict performance on other maps.

| View or transition | Samples | Median ms | p95 ms |
| --- | ---: | ---: | ---: |
| Main with ordinary HUD | 636 | 1.098 | 1.889 |
| Auxiliary only | 636 | 0.999 | 1.059 |
| Split | 636 | 1.109 | 1.324 |
| PiP | 636 | 1.128 | 1.517 |
| PiP expanding to auxiliary | 636 | 1.101 | 1.206 |
| Wipe from main to auxiliary | 892 | 1.048 | 1.439 |
