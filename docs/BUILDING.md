# Building

## You need

- Windows 10 or 11
- Visual Studio or its Build Tools, with **Desktop development with C++**. The code is known to build with Visual
  Studio 2026. The scripts find it by themselves.
- Python 3.9 or newer. The build needs no extra packages; the bump tools need `numpy scipy pillow xxhash`.

## From a clone to the zip

```
python tools/get_dxvk.py
python package/build_release.py
```

The first command downloads the official DXVK 3.1.1 release, checks it against a known hash and puts its two 32-bit
DLLs in `ffxichain/payload/`. The second builds everything and leaves a folder and a zip in `package/dist/`. Neither
one touches the game. Unzip the result and run `install.bat`, as in the [README](../README.md).

## Step by step

`package/build_release.py` runs these for you:

| Step | Command | Result |
|---|---|---|
| The DLL | `powershell -ExecutionPolicy Bypass -File merged\build.ps1 -Share` | `merged/share/d3d8.dll` |
| Settings program | `csc /target:winexe /out:FFXIGraphics.exe FFXIGraphics.cs` in `gui/` | `gui/FFXIGraphics.exe` |
| Zip | copies those with the installer, notices and data | `package/dist/` |

`merged/share/ffxigraphics.ini` holds the default settings and is built into the DLL. If the ini is missing at game
start, the DLL writes that one.

**The build id.** `build.ps1` hashes every source file, the DXVK files and the default ini. The first 12 digits are
the build id, and the DLL unpacks itself to `%LOCALAPPDATA%\FFXIChain\<build id>\`, so two builds never share files.
A changed comment gives a new id too.

**Without `-Share`** the script makes a build that also contains dgVoodoo as a second renderer. It then needs
`real_d3d9.dll` (dgVoodoo's 32-bit `D3D9.dll`) and `ffxigraphics.ini` in `ffxichain/payload/`. Never pass that build on.

## After changing a shader

The compiled shaders (`*_ps.h`, `*_vs.h`, `*_cs.h` in `d3d9bias/`) are checked in, so a normal build doesn't compile
them. After editing an `.hlsl` file, compile its headers with `fxc`. `d3d9bias/build_shaders.py` lists the exact
profile, entry point and options for each one, and checks that the headers still match their sources:

```
python d3d9bias/build_shaders.py d3d9bias C:\temp\shaders
```

A line that says `DIFFERENT` for the shader you edited is expected: copy that `.h` over the old one.
`build.ps1` stops if `relief_vs.h` or `relief_ps.h` is older than `relief.hlsl`.

## Rules worth keeping

- The first bytes of the `Direct3DCreate8` export must stay `mov edi,edi / push ebp / mov ebp,esp`. Windower copies
  them to a new address, and code that depends on where it is crashes the game at start.
- Nothing heavy in `DllMain`. Start-up work waits for the first `Direct3DCreate8`.
- FFXI is 32-bit. Memory is tight with HD textures, so large files are read one record at a time.
- `gui/FFXIGraphics.cs` is built with .NET Framework 4's compiler: C# 5 at most.
- Don't run `merged\d3d8.dll` tests against the game folders. Every test script copies what it needs to `%TEMP%`.
