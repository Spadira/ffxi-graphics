"""relieftest's pictures against the surface worked out here from the DAT heights (no shader code shared)."""
import sys, os, struct, glob, re, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); from build_index import sobel
T = os.path.join(os.environ['TEMP'], 'fxrelief_' + (sys.argv[1] if len(sys.argv) > 1 else 'dxvk') + '_%d', 'out')
def img(r, n): return np.fromfile(os.path.join(T % r, n + '.raw'), np.uint8).reshape(512, 512, 4)[..., 2::-1].astype(float)
b = open(os.path.join(os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'), 'ROM', '92', '24.DAT'), 'rb').read()
h = np.frombuffer(b[377584 + 48:377584 + 48 + 131072], np.uint8).reshape(256, 512) / 255.
# cc = correlation, the measure used throughout: 1 = the same surface, 0 = nothing in common
su, sv = sobel(h); cc = lambda a, c: float(np.corrcoef(a.ravel(), c.ravel())[0, 1]) if a.std() > 1e-9 and c.std() > 1e-9 else 0
col = np.array([0xC0, 0xA0, 0x80]) / 255; X, Y = np.meshgrid((np.arange(512) + .5) / 256 - 1, 1 - (np.arange(512) + .5) / 256)
def surf(o):  # height gradient over the screen's x (right) and y (up): h(u(x,y), v(x,y)) sampled per texel, 2 rows of the map tall
    x, y = np.meshgrid(np.arange(512), np.arange(512)); p = 511 - x if o & 1 else x; q = 511 - y if o & 2 else y
    if o & 4: u, v = q % 512, p % 256; a, c = su[v, u], sv[v, u]; gx = c * (-1 if o & 1 else 1); gd = a * (-1 if o & 2 else 1)
    else: u, v = p % 512, q % 256; a, c = su[v, u], sv[v, u]; gx = a * (-1 if o & 1 else 1); gd = c * (-1 if o & 2 else 1)
    n = np.stack([-gx, gd, -np.ones_like(gx)], -1); return n / np.linalg.norm(n, axis=-1, keepdims=True)   # y up, facing -z
def L(az, el): az, el = np.radians(az), np.radians(el); return np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), -np.sin(el)])
# 1. sunlight from four sides on the surface turned and mirrored all eight ways
bad = 0
for o in range(8):
    r = []
    for a in (20, 110, 200, 290):
        n = 'sun_o%d_a%d' % (o, a); want = 510 * .9 * col * np.clip(surf(o) @ L(a, 45), 0, 1)[..., None]; g, f = img(0, n), img(1, n); want = np.clip(want, 0, 255)
        r.append((cc(g[..., 0], want[..., 0]), cc(f[..., 0], want[..., 0]), abs(f - want).mean(), f.mean() / g.mean()))
    r = np.array(r); print('orient %d: match with the true surface, game %.2f, relief %.3f (worst %.3f), mean error %.2f of 255, brightness x%.3f' % (o, r[:, 0].mean(), r[:, 1].mean(), r[:, 1].min(), r[:, 2].mean(), r[:, 3].mean())); bad += r[:, 1].min() < .97
# 2. a flat map must look as it does in the game, under every light and fog mode
for n in ('flat_sun', 'flat_lamp', 'flat_curved', 'flat_fog', 'flat_nofog', 'flat_away', 'flat_short', 'flat_table', 'flat_tablew', 'flat_tablep', 'flat_tablepw', 'flat_two'):
    d = abs(img(0, n) - img(1, n)); print('%-12s flat map, game vs relief: max difference %d, mean %.3f; picture %.0f..%.0f' % (n, d.max(), d.mean(), img(0, n).min(), img(0, n).max())); bad += d.max() > 4
# 3. depth must be bit-equal, or the game's later passes over the same surface would miss it
for n in ('zequal',):
    for r in (0, 1): m = (img(r, n) == [255, 0, 255]).all(-1); g = img(r, 'flat_fog'); print(n, 'relief', r, 'pixels that missed the depth:', int(m.sum()))
    a, c = [(img(r, n) == [255, 0, 255]).all(-1) for r in (0, 1)]; bad += (a != c).any()
print('state block vs plain: max difference', abs(img(1, 'stateblock') - img(1, 'sun_o0_a20')).max(), '| game', abs(img(0, 'stateblock') - img(0, 'sun_o0_a20')).max())
for n, m in (('blockown', 'sun_o0_a20'), ('rewrite_a', 'sun_o0_a20')):
    d = abs(img(1, n) - img(1, m)).max(); print('%s vs %s: max difference %d | game %d' % (n, m, d, abs(img(0, n) - img(0, m)).max())); bad += d > 2
# 4. relief in shade and in lamp light: follows the surface, average brightness unchanged
for k in ('amb', 'lamp'):
    for o in range(4):
        g, f = img(0, '%s_o%d' % (k, o))[..., 0], img(1, '%s_o%d' % (k, o))[..., 0]; q = f / np.maximum(g, 1); S = L(20, 45)
        if k == 'amb': up = np.array([0, -1, 0.]); side = S - up * (S @ up); side /= np.linalg.norm(side); w = surf(o) @ (.707 * up + .707 * side)
        else:
            lp = np.array([[-.5, .4, .1], [.6, .5, .2], [.3, -.6, 0], [-.6, -.5, .25]]); w = 0; P = np.stack([X, Y, np.full_like(X, .5)], -1)
            for i, l in enumerate(lp): V = l - P; d2 = (V ** 2).sum(-1); w = w + (.7, 1, .7, 1)[i] * np.clip((V * surf(o)).sum(-1), 0, None) * d2 ** -1.5
            w0 = 0
            for i, l in enumerate(lp): V = l - P; d2 = (V ** 2).sum(-1); w0 = w0 + (.7, 1, .7, 1)[i] * V[..., 2] * -1 * d2 ** -1.5
            w = w / w0
        print('%s orient %d: relief follows the true surface %.2f, mean brightness x%.3f, texel spread %.1f%%' % (k, o, cc(q, w), f.mean() / g.mean(), 100 * q.std())); bad += cc(q, w) < .85
# 5. [Bump] Extend on a zone texture without a map of its own
from glob import glob as gl
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'bumpaudit')); from dxtlib import dds
z = os.environ.get('FFXI_TEST_DDS') or gl(r'C:\Program Files (x86)\PlayOnline\SquareEnix\PlayOnlineViewer\capture_202611*\tex_3BED888550E3A1CC.dds')[0]; C = dds(z); hz = .28 * (C[..., :3] @ [.299, .587, .114]) / 255; zu, zv = sobel(hz); hh, ww = hz.shape
for o in range(4):
    if not os.path.exists(os.path.join(T % 1, 'ext_o%d.raw' % o)): continue
    x, y = np.meshgrid(np.arange(512), np.arange(512)); p = 511 - x if o & 1 else x; q = 511 - y if o & 2 else y
    gx = zu[q % hh, p % ww] * (-1 if o & 1 else 1); gd = zv[q % hh, p % ww] * (-1 if o & 2 else 1); n = np.stack([-gx, gd, -np.ones_like(gx)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True)
    g, f = img(0, 'ext_o%d' % o)[..., 0], img(1, 'ext_o%d' % o)[..., 0]; w = np.clip(n @ L(20, 35), 0, 1)
    print('extend orient %d (%dx%d zone texture): relief follows its brightness %.2f, game picture %.0f..%.0f, mean x%.3f, spread %.1f%%' % (o, ww, hh, cc(f, w), g.min(), g.max(), f.mean() / g.mean(), 100 * (f / g).std())); bad += cc(f, w) < .9
print('reuse_b vs map A picture: correlation %.2f (must not be the same map)' % cc(img(1, 'reuse_b')[..., 0], img(1, 'sun_o0_a20')[..., 0]))
for n in ('flat_nofog', 'flat_fog'):
    for y in (60, 200, 256, 400): print(n, y, [(img(0, n)[y, x].astype(int).tolist(), img(1, n)[y, x].astype(int).tolist()) for x in (60, 200, 300, 420)])
print('PROBLEMS', bad)
for f in glob.glob(os.path.expandvars(r'%LOCALAPPDATA%\FFXIChain\*\d3d9bias.log')): pass
