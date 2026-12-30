# Settings

Everything is in `ffxigraphics.ini`, and most of it is in `FFXIGraphics.exe` too. The ini explains each value where it
stands. This page covers what the sections are for. The defaults are in
[`merged/share/ffxigraphics.ini`](../merged/share/ffxigraphics.ini).

**Live** settings change the running game within a second. **Start** settings need a restart.

| Section | What it is for | When |
|---|---|---|
| `[Chain]` | Renderer, presenter, frame limit, scene size, visibility tests | `FrameLimit`, `BackgroundFPS`, `BatchUI`, `AsyncReadback...` and `ReadbackDedupe` live; the rest start |
| `[DXVK]` | Passed on to DXVK: any `d3d9.*` or `dxvk.*` option | Start |
| `[Post]` | SMAA, TAA, bloom, glow, sharpening, colour | Live |
| `[AO]` | Ambient occlusion | `Enabled` start; the rest live |
| `[Lights]` | Per-pixel lamps, highlight roll-off, limits | Live |
| `[Bump]` | Bump maps | Live |
| `[Shadows]` | Shadow lift, merging, optional sun shadows | Live |
| `[Mips]` | Sharpness of distant textures, foliage | Live; `Foliage` after changing zone |
| `[ZoneLights]`, `[Glow]` | Light at home points, lamps you add yourself | Live |
| `[Depth]`, `[FlagRules]` | Flags and banners drawn just in front of their walls | Live |
| `[Rules]`, `[Bias]` | Depth fixes for single meshes | Live |
| `[Fixes]` | Fixes to the game itself | Start (`GameSpeed` live) |
| `[Debug]` | Logs and test switches; all off | Mixed |

## Worth knowing

**Frame limit.** The game is made for 30 frames a second and plays well up to 60. Above 60 the world runs too fast, so
`FrameLimit = 60` is the default. `[Fixes] GameSpeed = 1` re-times the game for higher rates. It is off by default
because it looked jittery in play.

**Bumps.** `Strength` is how deep they are: 1 is the game's own depth, 0.25 is a subtle finish. `Relief = 1` lights
them from the right side. `Extend` invents bumps from brightness and should stay 0; it puts them on paint and signs.

**Lamp sharing.** `[Lights] Share` lets nearby lamps light every surface. It breaks the lighting in many places, so it
is 0.

**`[Fixes]`** isn't in the default ini because everything useful is already on. Add the section to switch one off:

```ini
[Fixes]
TrueBox = 1          ; characters stay visible past 1000 pixels
PadSearch = 1        ; no quarter-second pause every 91 frames without a gamepad
ZoneGap = 1          ; no crash when a character appears during a zone change
TextureMemory = 320  ; MB for textures and models; the game's own is 192, 0 = leave it
GameSpeed = 0        ; correct speed above 60 frames a second
```

**A character of its own.** `ffxigraphics.<Name>.ini` next to the main file holds only what differs for that
character. Live settings only.

## Adding a depth rule

For a mesh that flickers against another one:

```ini
[Rules]
AnyName = <triangles> <texture id> <bias> [<slope>]
```

A positive bias pulls the mesh towards the camera. 0 triangles means any count. To find the numbers, put a file
called `d3d9_list.txt` with `0` in it in the game folder while you look at the problem. The add-on logs what it drew
and deletes the file. `d3d9bias/rules.inc` describes the other listings. Use the smallest value that works: a rule
applies to every copy of that mesh in the game.
