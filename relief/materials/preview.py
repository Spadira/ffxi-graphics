"""Game now | bumps turned the right way | with the material list, for every texture. Same light, colour and strength."""
import numpy as np, csv, sys
from PIL import Image, ImageDraw
from matbump import *
Z = sys.argv[1]; z = np.load(Z + '/tex.npz'); S = spec(Z + '.txt'); N = [r['name'].split()[-1] for r in csv.DictReader(open(Z + '/list.csv'))]; assert set(N) == set(S), set(N) ^ set(S)
# brightness of the surface in side light; swap = the game's exchanged axes
def lit(C, su, sv, k, swap=False):
    if swap: su, sv = sv, su
    n = np.stack([-su * k, -sv * k, np.ones_like(su)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True); L = np.array([-.55, -.45, .7]); L /= np.linalg.norm(L)
    f = np.clip(n @ L, 0, 1); return f / L[2]
# per texture: game now, axes corrected, our list; each as grey and on the picture
R_ = list(csv.DictReader(open(Z + '/list.csv'))); P = 232; cells = []; K = 1
for k, n in enumerate(N):
    r_ = R_[k]; w, h = int(r_['w']), int(r_['h']); H = z['h%d' % k] if 'h%d' % k in z else np.zeros((h, w)); C = shrink(z['c%d' % k], w, h); D, L = heights(C, S[n]); D = quiet(D, L, H) if H.any() and Z != 'rulude' else D; g = sobel(H); d = sobel(D); M = list(MAT)
    print('%-9s' % n, ' '.join('%s %.3f>%.3f' % (M[i], rms(*g, L == i), rms(*d, L == i)) for i in np.unique(L)))
    if all(m == 'none' for m, _ in S[n]): continue
    row = []
    for f in ((lit(C, *g, K, True), lit(C, *g, K), lit(C, *d, K)) if H.any() else (lit(C, *d, 0), lit(C, *d, .5), lit(C, *d, K))): row += [f[..., None] * .5 * 255 * np.ones(3), C[..., :3] * .8 * (.4 + .6 * f[..., None])]
    I = Image.new('RGB', (6 * (P + 3), P + 15)); dr = ImageDraw.Draw(I); dr.text((2, 1), n, fill='yellow')
    for j, x in enumerate(row): q = Image.fromarray(np.clip(x, 0, 255).astype(np.uint8)); s = P / max(q.size); I.paste(q.resize((int(w * s), int(h * s)), 1), (j * (P + 3), 14))
    cells.append(I)
for i in range(0, len(cells), 8):
    c = cells[i:i + 8]; I = Image.new('RGB', (c[0].size[0], len(c) * c[0].size[1])); [I.paste(x, (0, j * x.size[1])) for j, x in enumerate(c)]; I.save(Z + '/prev_%d.png' % (i // 8))
