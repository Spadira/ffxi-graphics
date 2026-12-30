"""The renderer's pictures for one of the zone's maps against the surface worked out here from the material list.
Usage: check_zone.py <tag> <name> [<zone>]   (after run_relieftest.ps1 -Relief pkg -MapA <dump> -Tag <tag>)"""
import sys, os, csv, numpy as np
from matbump import *
tag, name = sys.argv[1:3]; zn = sys.argv[3] if len(sys.argv) > 3 else 'rulude'; T = os.path.join(os.environ['TEMP'], 'fxrelief_dxvk' + tag + '_%d', 'out')
img = lambda r, n: np.fromfile(os.path.join(T % r, n + '.raw'), np.uint8).reshape(512, 512, 4)[..., 2::-1].astype(float)
z = np.load(zn + '/tex.npz'); N = [r['name'].split()[-1] for r in csv.DictReader(open(zn + '/list.csv'))]; k = N.index(name); H = z['h%d' % k]; h, w = H.shape
D, L = heights(shrink(z['c%d' % k], w, h), spec(zn + ('_all.txt' if os.path.exists(zn + '_all.txt') else '.txt'))[name]); D = D if zn == 'rulude' else quiet(D, L, H.astype(float)); cc = lambda a, b: float(np.corrcoef(a.ravel(), b.ravel())[0, 1]) if a.std() > 1e-6 and b.std() > 1e-6 else 0
def at(m, u, v):  # bilinear, wrapping
    x, y = u * w - .5, v * h - .5; x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int); a, b = x - x0, y - y0; g = lambda i, j: m[(y0 + j) % h, (x0 + i) % w]
    return (g(0, 0) * (1 - a) + g(1, 0) * a) * (1 - b) + (g(0, 1) * (1 - a) + g(1, 1) * a) * b
# the surface normal at every pixel, from our heights and from the game's
X, Y = np.meshgrid(np.arange(512) + .5, np.arange(512) + .5); out = []
for su, sv in (sobel(D), sobel(H)):
    r = []
    for vs in (1,):   # the test's quad shows one texel per pixel, repeating
        u, v = X / w, Y / h * vs; a, c = at(su, u, v), at(sv, u, v); n = np.stack([-a, c, -np.ones_like(a)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True); r.append((n, v))
    out.append(r)
def sun(az, el=45): az, el = np.radians(az), np.radians(el); return np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), -np.sin(el)])
col = np.array([0xC0, 0xA0, 0x80]) / 255; R = []
# four sun directions
for a in (20, 110, 200, 290):
    f = img(1, 'sun_o0_a%d' % a); g = img(0, 'sun_o0_a%d' % a); best = None
    for i in (0,):
        want = np.clip(510 * .9 * col * np.clip(out[0][i][0] @ sun(a), 0, 1)[..., None], 0, 255); q = (cc(f, want) if False else cc(f[..., 0], want[..., 0]), abs(f - want).mean(), cc(f[..., 0], np.clip(out[1][i][0] @ sun(a), 0, 1)), i)
        if best is None or q[0] > best[0]: best = q
    v = out[0][best[3]][1]; lab = L[(v * h).astype(int) % h, X.astype(int) % w]; no = np.isin(lab, [list(MAT).index('none')])
    from scipy.ndimage import binary_erosion
    no = binary_erosion(no, iterations=4)
    R.append(best[:3] + ((g[no][:, 0].std(), f[no][:, 0].std()) if no.any() else (0, 0)))
R = np.array(R); print('%s: match with the list %.3f (worst %.3f), mean error %.2f of 255, match with the game\'s own heights %.2f; painted areas: brightness spread %.1f before, %.2f now' % (name, R[:, 0].mean(), R[:, 0].min(), R[:, 1].mean(), R[:, 2].mean(), R[:, 3].mean(), R[:, 4].mean()))
