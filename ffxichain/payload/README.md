# Payload

The files `merged/merged.rc` builds into `d3d8.dll`. None of them is checked in.

- `dxvk_d3d8.dll`, `dxvk_d3d9.dll`: DXVK 3.1.1, 32-bit. `python tools/get_dxvk.py` puts them here.
- `real_d3d9.dll`: dgVoodoo's 32-bit `D3D9.dll`. Only for a build without `-Share`, which may not be passed on.
- `ffxigraphics.ini`: default settings for that build and for the tests. Copy `merged/share/ffxigraphics.ini`.
