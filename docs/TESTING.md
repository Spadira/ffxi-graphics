# Testing

The tests are small programs that draw FFXI-like scenes through the real `d3d8.dll` and read the picture back. They
need a graphics card but not the running game. Each explains itself at the top of its source.

Build the DLL first. The scripts expect `merged/d3d8.dll` and `ffxichain/payload/ffxigraphics.ini`; after a `-Share`
build, copy them from `merged/share/`:

```
copy merged\share\d3d8.dll merged\
copy merged\share\ffxigraphics.ini ffxichain\payload\
```

| Run | Checks |
|---|---|
| `merged\build_tests.ps1` | Compiles the test programs |
| `merged\smoketest.exe <full path of d3d8.dll>` | Starts, finds DXVK, shows a few frames. Prints `ok` |
| `merged\fftest_run.ps1 -Backend dxvk` | Per-pixel lighting against the game's own, nine scenes. Normal: mean difference up to 0.03 and at most about 230 values off, where a lamp's edge falls between two corners of the mesh |
| `merged\shadowtest_run.ps1` | Shadows stay on the ground. The old method (first block) leaks onto the wall; with the lift (second block) every `leak` must be 0 |
| `merged\lamphold_run.ps1`, `merged\glowlog_run.ps1` | Lamps that drop out for a moment; the glow log |
| `python relief\regress.py <old dll> <new dll>` | With `Relief` off, both draw identical bytes |
| `relief\run_relieftest.ps1`, then `python relief\check.py` | Bumps against the surface computed from the heights. Must end with `PROBLEMS 0` |

Set `FFXICHAIN_NOBOX=1` to get start-up errors as text instead of a message box.

**Two traps.** A test ini must contain `[Chain] Backend = dxvk`. And the DLL always logs to
`%LOCALAPPDATA%\FFXIChain\<build id>\`, so a test overwrites the log of a real session with the same build;
`relief/keep_log.py` sets that one aside.

The relief tests need dumped normal maps. Set `[Debug] BumpSource = 1` and walk around: they appear in
`%LOCALAPPDATA%\FFXIChain\bumpsrc`. Set `FFXI_TEST_DDS` to any uncompressed or DXT `.dds` that no list names.

## Before giving a build to anyone

1. `package/build_release.py` finishes without a complaint.
2. The smoke test prints `ok` with the DLL from the zip.
3. `install.bat` and `uninstall.bat` work on a **copy** of the folder layout. Set `LOCALAPPDATA` to a test folder
   first: uninstalling deletes `%LOCALAPPDATA%\FFXIChain`, bump files included.
4. Play: change zone, open menus, fight in a crowd.
