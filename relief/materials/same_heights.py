"""Are the installed package's heights unchanged in the new one? Usage: same_heights.py <old pkg> <new pkg>. Also lists same-name maps left alone."""
import sys, struct
A, B = sys.argv[1:]
# R: heights per entry of relief.bin; O: heights per hash of relief_own.bin
def load(p):
    b = open(p + '/relief.bin', 'rb').read(); f = open(p + '/relief_fix.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; R = {}
    for i in range(n):
        o = 12 + 552 * i; at = struct.unpack_from('<I', b, o + 20)[0]
        if at: w, h = struct.unpack_from('<HH', f, at); R[i] = (b[o + 32:o + 40].decode('latin-1').strip(), w, h, f[at + 4:at + 4 + 2 * w * h])
    o = open(p + '/relief_own.bin', 'rb').read(); O = {}
    for k in range(struct.unpack_from('<I', o, 4)[0]):
        x, at, w, h = struct.unpack_from('<QIHH', o, 8 + 16 * k); O[x] = f[at:at + 4 + 2 * w * h]
    return R, O
(a, ao), (b, bo) = load(A), load(B); d = [i for i in a if b.get(i) != a[i]]
print('maps: old %d new %d, changed or lost %d %s' % (len(a), len(b), len(d), [(b.get(i) and b[i][:3], a[i][:3]) for i in d[:20]]))
print('own: old %d new %d, changed or lost %d' % (len(ao), len(bo), sum(bo.get(x) != ao[x] for x in ao)))
