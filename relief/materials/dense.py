"""Every texture small: picture | the game's bumps turned the right way | ours, all lit the same. Usage: dense.py <zone>"""
import sys, os, csv, numpy as np
from PIL import Image, ImageDraw
from matbump import *
Z = sys.argv[1]; z = np.load(Z + '/tex.npz'); S = spec(Z + ('_all.txt' if os.path.exists(Z + '_all.txt') else '.txt')); R = list(csv.DictReader(open(Z + '/list.csv'))); P = 129; X = 12; Y = 9; L0 = np.array([-.55, -.45, .7]); L0 /= np.linalg.norm(L0)
# a height field in side light, as grey
def lit(h, k=1): a, b = sobel(h); n = np.stack([-a * k, -b * k, np.ones_like(a)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True); return np.clip(n @ L0, 0, 1) / L0[2] * 128
# D gets the same limits as in build_fix.py, so this is what the game will show
cells = []
for k, r in enumerate(R):
    n = r['name'].split()[-1]; w, h = int(r['w']), int(r['h']); C = shrink(z['c%d' % k], w, h); D, L = heights(C, S[n]); H = z['h%d' % k].astype(float) if 'h%d' % k in z else np.zeros((h, w)); D = quiet(D, L, H) if H.any() else typical(D, L)
    I = Image.new('RGB', (P * 3 + 4, P + 13)); ImageDraw.Draw(I).text((1, 0), n + ('' if D.any() else '  FLAT'), fill='yellow')
    for j, x in enumerate((C[..., :3], lit(H)[..., None] * np.ones(3), lit(D)[..., None] * np.ones(3))): q = Image.fromarray(np.uint8(np.clip(x, 0, 255))); s = P / max(q.size); I.paste(q.resize((int(w * s), int(h * s)), 1), (j * P, 12))
    cells.append(I)
for i in range(0, len(cells), 36):
    I = Image.new('RGB', (4 * (P * 3 + 4), 9 * (P + 13))); [I.paste(x, (j % 4 * x.size[0], j // 4 * x.size[1])) for j, x in enumerate(cells[i:i + 36])]; I.save(Z + '/dense_%02d.png' % (i // 36))
