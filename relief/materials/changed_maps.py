"""Maps two packages differ on, each against the game's own map. Usage: changed_maps.py <old pkg> <new pkg>"""
import sys, struct, numpy as np
# per entry pointed at our heights: name, size, heights, and where the game's own map is
def load(p):
    b = open(p + '/relief.bin', 'rb').read(); f = open(p + '/relief_fix.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; P = b[12 + 552 * n:]; R = {}
    for i in range(n):
        o = 12 + 552 * i; pp, off = struct.unpack_from('<II', b, o); at = struct.unpack_from('<I', b, o + 20)[0]
        if at: w, h = struct.unpack_from('<HH', f, at); R[i] = (b[o + 32:o + 40].decode('latin-1').strip(), w, h, f[at + 4:at + 4 + 2 * w * h], P[pp:P.index(b'\0', pp)].decode('mbcs'), off)
    return R
a, c = load(sys.argv[1]), load(sys.argv[2]); g = lambda D: np.stack([D - np.roll(D, 1, 0), D - np.roll(D, 1, 1)]).ravel()
for i in a:
    if i not in c or c[i][3] != a[i][3]:
        n, w, h, d, p, off = a[i]; H = np.fromfile(p, np.uint8, w * h, offset=off).reshape(h, w) / 255.
        X = [H] + [np.frombuffer(q, '<i2').reshape(h, w) / 65534. for q in (d, c[i][3] if i in c else d)]; s = [(g(x) ** 2).mean() ** .5 for x in X]
        print(n, p[-14:], 'match old %.3f new %.3f | steepness game %.4f old %.4f new %.4f' % (*(np.corrcoef(g(x), g(H))[0, 1] for x in X[1:]), *s))
