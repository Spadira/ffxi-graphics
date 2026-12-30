"""Heights for one texture from its picture and its materials (rulude.txt): joints, cracks and carving stay, painted
light and dark go. A running median holds the painted tone and its edges but not thin lines, so picture minus median
is what we want. Heights follow the game's own law, 0.28 x brightness."""
import numpy as np
from scipy.ndimage import median_filter, gaussian_filter
#           gain  reach (texels at 256)  steepest typical slope
MAT = {'none': (0, 4, 0), 'cloth': (.25, 3, .02), 'ground': (.6, 4, .045), 'rough': (.7, 4, .05), 'wood': (.8, 3, .07),
       'foliage': (.7, 4, .08), 'bark': (1, 6, .11), 'rock': (1.2, 8, .08), 'block': (1, 4, .09), 'carved': (.95, 7, .14), 'mortar': (-1, 5, .09)}
# Reads a list: "name: material; material x0 y0 x1 y1; ..." in sixteenths of the picture. Later areas paint over earlier ones.
def spec(path):
    S = {}
    for l in open(path):
        l = l.split('#')[0].strip()
        if not l: continue
        n, r = l.split(':'); p = [x.split() for x in r.split(';')]
        for q in p: assert q[0] in MAT and len(q) in (1, 5), l
        S[n.strip()] = [(q[0], tuple(map(float, q[1:])) or (0, 0, 16, 16)) for q in p]
    return S
def labels(s, w, h):  # material number per texel
    L = np.zeros((h, w), int); K = list(MAT)
    for m, (a, b, c, d) in s: L[int(round(b * h / 16)):int(round(d * h / 16)), int(round(a * w / 16)):int(round(c * w / 16))] = K.index(m)
    return L
# The slopes along u and v, with the kernel the client uses (wraps round, as the texture does)
def sobel(h):
    a = np.roll(h, 1, 0) + 2 * h + np.roll(h, -1, 0); b = np.roll(h, 1, 1) + 2 * h + np.roll(h, -1, 1)
    return np.roll(a, -1, 1) - np.roll(a, 1, 1), np.roll(b, -1, 0) - np.roll(b, 1, 0)
# How steep a surface is on average, over all of it or over the area m
def rms(a, b, m=None): q = a * a + b * b; return float(np.sqrt((q if m is None else q[m]).mean())) if m is None or m.any() else 0.
def heights(C, s):  # C: h,w,4 0..255 -> heights around 0
    h, w = C.shape[:2]; lum = .28 * (C[..., :3] @ np.array([.299, .587, .114])) / 255; L = labels(s, w, h); out = np.zeros((h, w)); big = max(w, h) / 256
    clear = C[..., 3] < 96 if any(m == 'foliage' for m, _ in s) else np.zeros((h, w), bool)  # elsewhere alpha is a shine mask
    if clear.any(): lum = np.where(clear, np.median(lum[~clear]), lum)
    for k, (m, (g, r, cap)) in enumerate(MAT.items()):
        A = L == k
        if not A.any() or not g: continue
        # detail = picture minus its running median; then scaled down if steeper than the material allows
        r = max(2, int(round(r * min(1, big)))); d = lum - median_filter(lum, 2 * r + 1, mode='wrap'); d = np.where(clear, 0, d)
        q = rms(*sobel(d), A); out[A] = (d * g * min(1, cap / max(q * abs(g), 1e-9)))[A]
    e = np.zeros((h, w), bool)  # no ledge where two areas meet
    for ax in (0, 1): e |= L != np.roll(L, 1, ax); e |= L != np.roll(L, -1, ax)
    return np.where(e, 0, out), L
def shrink(C, w, h):  # colour and alpha apart: PIL would multiply colour by alpha, which here is a shine mask
    from PIL import Image
    if C.shape[:2] == (h, w): return C.astype(float)
    return np.concatenate([np.array(Image.fromarray(C[..., :3]).resize((w, h), Image.BOX)), np.array(Image.fromarray(C[..., 3]).resize((w, h), Image.BOX))[..., None]], -1).astype(float)
def quiet(D, L, H):  # never steeper than the game's own bumps, material by material (12-27: the first zone "looked too strong")
    g, d, D = sobel(H), sobel(D), D.copy()
    for k in np.unique(L):
        A = L == k; a, b = rms(*g, A), rms(*d, A)
        if b > a: D[A] *= a / b
    return D

TYPICAL = [0, 4.3, 11, 11.4, 14.5, 15.9, 26.4, 19, 18.8, 23, 18.8]  # x 1000: median steepness of the game-limited ones, by material (12-27)
def typical(D, L):  # for textures the game has no height map for: never steeper than usual for their material
    g = np.hypot(D - np.roll(D, 1, 0), D - np.roll(D, 1, 1)); D = D.copy()
    for k in np.unique(L):
        A = L == k; b = np.sqrt((g[A] ** 2).mean()) * 1000
        if b > TYPICAL[k] > 0: D[A] *= TYPICAL[k] / b
    return D
