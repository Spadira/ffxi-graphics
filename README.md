# FFXI Graphics

A graphics upgrade for FINAL FANTASY XI in one file. `d3d8.dll` sits next to the game, takes over its
Direct3D 8 calls, runs them through [DXVK](https://github.com/doitsujin/dxvk) (Vulkan) and improves the picture on
the way. No game file is changed, and removing the DLL puts everything back.

```
FFXI (Direct3D 8)  ->  d3d8.dll: fixes, lights, bumps, effects  ->  DXVK (Vulkan)  ->  screen
```

## What it does

| | |
|---|---|
| **Performance** | Vulkan renderer, frame limit, tear-free presenter, shadow and text draws merged, visibility tests answered without waiting for the graphics card |
| **Picture** | SMAA, ambient occlusion, bloom, sharpening, colour controls; menus and text are never touched |
| **Light** | Lamps lit per pixel, bright surfaces roll off instead of going pure white, light at home points |
| **Bump maps** | The game's own bumps lit from the correct side, and hand-made lists that say what each surface is, so paint, signs and skin stay flat |
| **Fixes** | Flickering flags, decals and shadows; characters hidden above 1000 pixels; a zone-change crash; the pause every 91 frames without a gamepad; more texture memory for HD packs |

Most settings change while the game is running.

## Install

You need Windows 10 or 11 and a graphics card with an up-to-date Vulkan driver. It was tested with the retail game
started through Windower 4.

1. Download the `FFXI-Graphics-...zip` from the
   [latest release](https://github.com/Spadira/ffxi-graphics/releases/latest) (not "Source code"). You can also
   [build it yourself](docs/BUILDING.md).
2. Close FFXI and Windower or Ashita.
3. Unzip it anywhere and double-click `install.bat`. It finds the game by itself; if it can't, drag your
   `FINAL FANTASY XI` folder onto it. If it says it can't write there, run it as administrator.
4. Start FFXI as usual.

To change settings, run `FFXIGraphics.exe` in the `FINAL FANTASY XI` folder, or edit `ffxigraphics.ini` by hand:
every setting has a comment. See [docs/SETTINGS.md](docs/SETTINGS.md).

To remove it, double-click `uninstall.bat`.

## If something goes wrong

| Problem | Try |
|---|---|
| Won't start, black screen | Update the graphics driver. Then set `[Chain] D3D8 = d3d8to9` in both copies of `ffxigraphics.ini` |
| Stutter or uneven frames | `[Chain] Presenter = backend` |
| Things blink while you move | Lower `[Chain] AsyncReadbackTolerance`, or `AsyncReadback = 0` |
| Settings are a mess | Delete `ffxigraphics.ini` in both game folders and run `install.bat` again |
| You need to see what happened | `%LOCALAPPDATA%\FFXIChain\<build>\d3d9bias.log` |

There are two copies of the ini because the game loads the DLL from the folder of the program that starts it:
`PlayOnlineViewer` and `FINAL FANTASY XI`. The settings program writes both.

## What is where

| Folder | What it holds |
|---|---|
| `merged/` | The loader and the build script that make `d3d8.dll`, and the test programs |
| `d3d9bias/` | The add-on: every fix and effect, one module per file, and the shaders |
| `d3d8to9/` | crosire's Direct3D 8 to 9 converter, with our changes marked `FFXICHAIN` |
| `gui/` | The settings program |
| `package/` | Installer, licences, and the script that builds the zip |
| `relief/` | The bump map tools and the hand-made material lists |
| `remixshim/` | The texture decoder and texture table the bump tools use |
| `docs/` | The guides below |

## Guides

- [Building](docs/BUILDING.md): from a fresh clone to the zip
- [How it works](docs/ARCHITECTURE.md): the path of a frame, and what each module does
- [Settings](docs/SETTINGS.md)
- [Bump maps](docs/BUMPS.md): how they are made, and how to add or change one
- [Testing](docs/TESTING.md)

## Licence

Our own code is under the [MIT licence](LICENSE). Code from other projects keeps its own licence:
see [package/THIRD-PARTY-NOTICES.txt](package/THIRD-PARTY-NOTICES.txt).

FINAL FANTASY XI belongs to Square Enix. This is an unofficial project with no connection to them. Add-ons like this
are not covered by the game's terms of use, so using it is your own decision.
