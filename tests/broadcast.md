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
| `broadcast wipe 5` | Cover the image with the Overtake logo, switch under full coverage and reveal the new view. Use `main` to return. Each half takes 224 ms. |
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

## Capturing consecutive shots

After starting `video`, set `cl_videoPause 1` to pause audio and video
capture while leaving the encoder open. This lets you reposition the camera
between shots. After a seek, wait for normal playback to resume and use
`broadcast status` to check which players are available again. Set
`cl_videoPause 0` to resume capture and use `stopvideo` to finish the file.

## Round countdown and Hidden Fortress cameras

For demos and spectators, use `broadcast rounds on` to enable the automatic
preview. During a round countdown it ranks the scores already received and
shows one covered player per team. If one team's camera is unavailable,
the remaining camera gets the whole image above the score table. Clan Arena
also displays frags, deaths, damage and accuracy from the received scores.
As soon as the countdown ends, the client restores the ordinary output.
Use `broadcast rounds off` to disable the preview. It sends no extra requests.

While playing a Hidden Fortress demo, these configs replace the current
film director sequence. Use `dc clear` to return to the recorded view.

| Console command | Framing |
| --- | --- |
| `exec broadcast/hiddenfortress/cruce.cfg` | High crossing and lower passage |
| `exec broadcast/hiddenfortress/teleport.cfg` | Western teleport exit and escape lane |
| `exec broadcast/hiddenfortress/armadura.cfg` | Red armor pickup and lower approach |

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
sequence. Elimination and switching teams were tested with synthetic
snapshots.

### Connected spectator on a stock dedicated server

The Linux client at `b0e1b250` connected twice to a fresh SteamCMD install
of Quake Live Dedicated Server (app 349090, build 1168250, version 1069,
Linux x64). The server ran on loopback with a separate writable home
directory, no plugins and no edits to the distributed files. SHA-256
checks matched before and after the test for all 22 checked files,
including the executables, libraries, startup scripts, configuration and
game packages. The loaded client cgame matched the local V01 build.

Use the following launch options on a disposable instance with a fresh
`fs_homepath`. The built-in bots provide two targets during FFA warmup.

```sh
./run_server_x64.sh +set fs_homepath "$instance" +set net_ip 127.0.0.1 \
  +set net_port 28973 +set net_strict 1 +set sv_master 0 +set bot_enable 1 \
  +set bot_minplayers 2 +set serverstartup "map thunderstruck ffa"
```

The default server type (2) accepted the connection. A separate LAN-only
launch (type 1) rejected the loopback address. No public server, WAN link or
second human client was tested.

1. Connect with `connect 127.0.0.1:28973`, choose `team s` and check
   `broadcast status`. The spectator occupied slot 2 and could see 0 and 1.
2. After `follow 0`, use `broadcast split 1`, `broadcast pip 1` and
   `broadcast expand aux`. Player 1 filled the screen. A request for
   `broadcast wipe 8` kept player 1 because slot 8 was unavailable.
3. Use `broadcast cut main`, `broadcast wipe 1` and `broadcast wipe main`,
   allowing each transition to finish. The switch to 1 was observed under
   full coverage at server time 29491 ms. Normal follow returned to 0.
4. On reconnect, repeat `follow 0` and `broadcast pip 1`, then `follow 1`.
   The duplicate inset disappeared. `broadcast split 0` worked in reverse.
   After `broadcast cut 0`, `broadcast off` restored normal follow of 1.

At each sampled check, `cg_spectating` was 1 and `cg_splitClient` was empty,
including during active composition. The test did not compare network
packets.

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
