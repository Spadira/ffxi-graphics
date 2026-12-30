"""Maps of ours that are steeper than the game's own, by zone. Usage: steeper.py <pkg>"""
import sys, struct, numpy as np
from matbump import sobel
P_ = sys.argv[1]; b = open(P_ + '/relief.bin', 'rb').read(); f = open(P_ + '/relief_fix.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; P = b[12 + 552 * n:]; R = []
r = lambda h: np.sqrt(sum((x ** 2).mean() for x in sobel(h)))
# ratio of our steepness to the game's; over 1.02 is worth a look
for i in range(n):
    o = 12 + 552 * i; p, off, w, h = struct.unpack_from('<IIHH', b, o); at = struct.unpack_from('<I', b, o + 20)[0]
    if not at: continue
    D = np.frombuffer(f, '<i2', w * h, at + 4).reshape(h, w) / 65534.
    if not D.any(): continue
    with open(P[p:P.index(b'\0', p)].decode('mbcs'), 'rb') as g: g.seek(off); H = np.frombuffer(g.read(w * h), np.uint8).reshape(h, w) / 255.
    a, c = r(H), r(D); R.append((c / max(a, 1e-9), a, c, b[o + 32:o + 40].decode('latin-1').strip(), at, P[p:P.index(b'\0', p)].decode('mbcs')[-14:], np.corrcoef(H.ravel(), np.zeros(w * h) + D.ravel())[0, 1]))
R.sort(reverse=True); print(sum(x[0] > 1.02 for x in R), 'of', len(R)); [print('%.2f game %.3f ours %.3f %s at %d %s' % x[:6]) for x in R[:45] if x[0] > 1.02]
