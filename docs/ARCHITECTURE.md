# How it works

## Start

1. The game loads `d3d8.dll` from the folder of the program that started it. `DllMain` (`merged/merged.cpp`) only
   hooks the registry reads for the size of the 3D scene, because the game asks for it very early.
2. The first `Direct3DCreate8` call starts everything: the settings are read, DXVK is unpacked to
   `%LOCALAPPDATA%\FFXIChain\<build id>\`, `dxvk.conf` is written from the `[DXVK]` section, and the add-on loads DXVK.
3. The call then goes to DXVK's own Direct3D 8 front end, or to the built-in d3d8to9 (`[Chain] D3D8`). Both create
   their Direct3D 9 device through the add-on, which hooks it. From there on it doesn't matter which one runs.

## A frame

1. **The game draws the scene.** Each draw passes `beforeDraw` (`draw.inc`), which can skip it, move it slightly in
   depth, or change its shader for per-pixel light or bumps.
2. **The game clears depth a second time.** The scene is finished and the interface comes next. Here `scenePost`
   (`post.inc`) runs: ambient occlusion and sun shadows, TAA, SMAA, bloom, then colour and sharpening.
3. **The game draws the interface** on top, untouched.
4. **Present** (`device.inc`, `dxgipresent.inc`): the frame limit, then the picture goes to the window.

The settings thread (`settings.inc`) re-reads `ffxigraphics.ini` when it changes, which is why most settings work live.

## The add-on's modules

`d3d9bias.cpp` includes them all in dependency order, as one translation unit. Each file explains itself at the top.

| Area | Files |
|---|---|
| Foundations | `core.inc` hooks and log, `state.inc` shared state, `config.inc` settings files, `settings.inc` settings thread, `mathutil.inc` |
| What the game has set | `ffstate.inc`, `statehooks.inc`, `stateblocks.inc`, `texstage.inc`, `texid.inc` texture ids |
| Each draw | `draw.inc`, `perpixel.inc` shader choice, `rules.inc` depth rules, `device.inc` |
| Light | `ffpp.inc` per-pixel lighting, `lights.inc` lamp softening and memory, `shaderlamps.inc`, `glowlamps.inc`, `zonelamps.h` lamps from the zone data |
| Bumps | `relief.inc` with `relief.hlsl`; `bump.hlsl` is the older one. `nmap.inc` (ground maps) is off |
| Shadows | `shadows.inc`, `shadowbatch.inc` merges the pieces |
| Effects | `ao.inc`, `post.inc`, `taa.inc`, `depth.inc`, `glowfix.inc` the game's own glow |
| Textures | `mipfix.inc`, `mipfix_core.inc` distant foliage |
| Speed | `readback.inc`, `dedupe.inc`, `rbsig.inc` visibility tests; `dxgipresent.inc` presenter |
| The game itself | `gamefix.inc`, `squarescene.inc`, `truefps/` |
| Off by default | `fg.inc`, `fgmv.inc` frame generation |
| Finding problems | `perf.inc`, `profile.inc`, `framelog.inc`, `trace.inc`, `glowlog.inc`, `bumpsrc.inc`, `mipcheck.inc`, `rbshot.inc`, `shaders.inc` |

## Things about FFXI that cost time to find out

- Its projection is **right-handed** (`_34 = -1`). Fog depth is clip `w`.
- State blocks change device state behind the hooks, so tracked state goes stale. `stateblocks.inc` re-reads it.
- Its visibility tests draw a marker, copy it and read it back, dozens of times a frame. Each one makes the processor
  wait for the graphics card; `readback.inc` answers from two frames earlier.
- Medium shadows are blended draws with no depth write and no bias. Depth rules lift them just enough; too much and
  they show through walls.
- Depth rules find a mesh by **triangle count and texture**, so a rule applies to every copy in every zone. A texture
  pack changes the texture, and with it the id: rules then need a second line.
- The game makes its normal maps from 8-bit height maps when it loads, and gets the axes the wrong way round. See
  [BUMPS.md](BUMPS.md).
- Alpha usually tops out at 128, not 255, and on many textures it is a shine mask rather than transparency.
