"""Compares fftest_<scene>.raw from a PerPixel = 0 folder and a PerPixel = 1 folder (320x240 BGRA)."""
import sys, os, struct

# usage: fftest_diff.py <PerPixel 0 folder> <PerPixel 1 folder>   (fftest_run.ps1 calls it)
W, H = 320, 240  # fftest's default size; images from FFTEST_W / FFTEST_H runs need these changed
a_dir, b_dir = sys.argv[1], sys.argv[2]
for s in range(1, 10):
    name = f'fftest_{s}.raw'
    pa, pb = os.path.join(a_dir, name), os.path.join(b_dir, name)
    if not (os.path.exists(pa) and os.path.exists(pb)):
        print(f'scene {s}: missing image'); continue
    a, b = open(pa, 'rb').read(), open(pb, 'rb').read()
    diffs = [abs(a[i] - b[i]) for i in range(len(a)) if i % 4 != 3]  # B, G, R; the X byte is skipped
    big = sum(1 for d in diffs if d > 6)
    # pixels that are not fftest's clear colour 0x203040 (bytes 40 30 20), so an empty image shows up
    lit = sum(1 for i in range(0, len(a), 4) if a[i:i + 3] != bytes([0x40, 0x30, 0x20]))
    mean = sum(diffs) / len(diffs)
    print(f'scene {s}: max diff {max(diffs)}, mean {mean:.2f}, channels off by >6: {big} of {len(diffs)}, '
          f'drawn pixels {lit}, centre FF {tuple(a[(H//2*W+W//2)*4:(H//2*W+W//2)*4+3])} PP {tuple(b[(H//2*W+W//2)*4:(H//2*W+W//2)*4+3])}')
