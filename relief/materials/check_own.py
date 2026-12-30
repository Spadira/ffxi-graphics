"""Bumps of our own on a texture the game has none for: the renderer's picture against the surface worked out from the list.
Usage: check_own.py <tag> <zone> <name> | check_own.py <tag> off   (off: nothing may change)"""
import sys, os, csv, numpy as np
from matbump import *
T = os.path.join(os.environ['TEMP'], 'fxrelief_dxvk' + sys.argv[1] + '_%d', 'out'); img = lambda r, n: np.fromfile(os.path.join(T % r, n + '.raw'), np.uint8).reshape(512, 512, 4)[..., 2::-1].astype(float)
if sys.argv[2] == 'off':
    print(sys.argv[1], 'unlisted texture, Extend 0: max difference', max(abs(img(0, 'ext_o%d' % o) - img(1, 'ext_o%d' % o)).max() for o in range(4))); sys.exit()
zn, name = sys.argv[2:4]; z = np.load(zn + '/tex.npz'); R = list(csv.DictReader(open(zn + '/list.csv'))); k = [r['name'].split()[-1] for r in R].index(name); w, h = int(R[k]['w']), int(R[k]['h'])
D, L = heights(shrink(z['c%d' % k], w, h), spec(zn + ('_all.txt' if os.path.exists(zn + '_all.txt') else '.txt'))[name]); su, sv = sobel(D); zw = int(sys.argv[4]) if len(sys.argv) > 4 and sys.argv[4] != 'chr' else z['c%d' % k].shape[1]; zh = h * zw // w
az, el = np.radians(20), np.radians(35); S = np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), -np.sin(el)]); X, Y = np.meshgrid(np.arange(512), np.arange(512))
# m sampled at texture coordinates u, v (bilinear, wrapping), as the graphics card does
def at(m, u, v):
    x, y = u * w - .5, v * h - .5; x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int); a, b = x - x0, y - y0; g = lambda i, j: m[(y0 + j) % h, (x0 + i) % w]
    return (g(0, 0) * (1 - a) + g(1, 0) * a) * (1 - b) + (g(0, 1) * (1 - a) + g(1, 1) * a) * b
P = 'chr_o%d' if sys.argv[-1] == 'chr' else 'ext_o%d'
# four mirrorings; r = picture with bumps / picture without = what the bumps alone did
for o in range(4):
    f, g = img(1, P % o), img(0, P % o); p = 511 - X if o & 1 else X; q = 511 - Y if o & 2 else Y; u, v = (p + .5) / zw, (q + .5) / zh
    gx = at(su, u, v) * (-1 if o & 1 else 1); gd = at(sv, u, v) * (-1 if o & 2 else 1); n = np.stack([-gx, gd, -np.ones_like(gx)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True)
    ok = (g[..., 1] > 30) & (f[..., 1] < 250); r = (f[..., 1] / np.maximum(g[..., 1], 1))[ok]; want = np.clip(n @ S, 0, 1)[ok]
    up = np.array([0, -1, 0.]); side = S - up * (S @ up); side /= np.linalg.norm(side)
    both = max((np.corrcoef(r, (.6 * np.clip(n @ S, 0, 1) + .3 * np.clip(1 + n @ (.707 * uu + .707 * ss) - (-(.707 * uu + .707 * ss)[2]), .5, 1.5))[ok])[0, 1], i) for i, (uu, ss) in enumerate([(a * up, b * d) for a in (1, -1) for b, d in ((1, side), (1, np.array([1., 0, 0])), (1, S * [1, 0, 1] / np.linalg.norm(S * [1, 0, 1])))]))
    lab = L[(v * h).astype(int) % h, (u * w).astype(int) % w]; from scipy.ndimage import binary_erosion
    no = binary_erosion(lab == list(MAT).index('none'), iterations=5)
    print('%s orient %d: sun alone %.3f, sun and shade %.3f, brightness x%.3f, bump strength %.1f%%%s' % (name, o, np.corrcoef(r, want)[0, 1], both[0], f.mean() / g.mean(), 100 * r.std(), '; flat areas change by at most %d' % abs(f - g)[no].max() if no.any() else ''))
