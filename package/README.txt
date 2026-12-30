FFXI Graphics Upgrade  (version: see files\VERSION.txt)
=====================

A DirectX upgrade for FINAL FANTASY XI: the game's old Direct3D 8 renderer runs through DXVK (Vulkan)
with extra effects on top. It is one file, d3d8.dll, next to the game. Nothing in the game's own files
is changed, and uninstall.bat puts everything back.

What you get
  - Modern Vulkan renderer (DXVK) with a smooth frame-paced presenter and a frame-rate cap
  - Anti-aliasing (SMAA), bloom, ambient occlusion, sharpening and colour controls
  - Per-pixel lights, coloured lamps for street lights / home points / waypoints, softer light edges
  - Fixes for flickering ground decals and shadows (z-fighting), sharper textures at a distance
  - A settings program (FFXIGraphics.exe); most settings change while the game is running

HD textures are NOT included; they come separately.

Requirements
  - Windows 10 or 11
  - A graphics card with Vulkan support and up-to-date drivers
    (NVIDIA GTX 900 series or newer, AMD RX 400 or newer, Intel Arc / recent Intel iGPU)
  - Tested with the retail game started through Windower 4.

Install
  1. Close FFXI (and Windower / Ashita).
  2. Unzip this folder anywhere (Desktop is fine).
  3. Double-click install.bat.
     - It finds FINAL FANTASY XI by itself. If it can't, paste the folder path when it asks,
       or drag your FINAL FANTASY XI folder onto install.bat.
     - If it says it can't write to the game folder: right-click install.bat > Run as administrator.
       (The default install under C:\Program Files (x86) needs this.)
  4. Start FFXI as usual.

  It puts d3d8.dll, ffxigraphics.ini and ffxi_zonelights.txt in both the FINAL FANTASY XI and the
  PlayOnlineViewer folders, and FFXIGraphics.exe in the FINAL FANTASY XI folder. A d3d8.dll that was
  already there is kept as d3d8.dll.before-ffxigraphics. Installing a newer version over an older one
  keeps your settings (the new defaults are saved next to them as ffxigraphics.ini.new).

Settings
  Run FFXIGraphics.exe in the FINAL FANTASY XI folder (make a Desktop shortcut to it if you like).
  Changes are saved straight away to both ffxigraphics.ini files. Settings marked "restart" need the
  game restarted. You can also edit ffxigraphics.ini by hand; every setting has a comment.
  Different settings per character: see the top of ffxigraphics.ini.

Uninstall
  Close FFXI and double-click uninstall.bat (Run as administrator if it asks). It removes the files,
  restores a d3d8.dll that was there before, and keeps your settings as ffxigraphics.ini.uninstalled.

If something goes wrong
  - The game won't start / black screen / crash at start: your card or driver may not handle Vulkan.
    Update the graphics driver first. If that doesn't help, open ffxigraphics.ini (both copies) and
    under [Chain] change
        D3D8 = dxvk     to     D3D8 = d3d8to9
    If it still fails, your card can't run this upgrade: run uninstall.bat.
  - Stutter or odd frame pacing: in [Chain] try  Presenter = backend
  - Something looks wrong after changing settings: delete ffxigraphics.ini in both folders and run
    install.bat again to get the defaults back.
  - Log files (useful when asking for help): %LOCALAPPDATA%\FFXIChain\<build>\d3d9bias.log
    (type %LOCALAPPDATA%\FFXIChain into the Explorer address bar).
  - Windows "protected your PC" when starting FFXIGraphics.exe: click More info > Run anyway.
    The installer normally clears that mark.

Credits and licences: see THIRD-PARTY-NOTICES.txt.
