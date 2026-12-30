"""What changed between two packages. Usage: cmp_pkg.py <old> <new> <chara batch>...
Every bump the old package had must be the same in the new one; anything new must be in the batches named."""
import sys, struct, csv, numpy as np
old, new, B = sys.argv[1], sys.argv[2], sys.argv[3:]
fx = [np.memmap(p + '/relief_fix.bin', np.uint8, 'r') for p in (old, new)]
def blob(i, at): w, h = struct.unpack('<HH', fx[i][at:at + 4].tobytes()); return w, h, fx[i][at + 4:at + 4 + 0]
def size(i, at, w, h): return fx[i][at:at + 4 + 2 * w * h]
# relief_own.bin as {hash: (place, w, h)}
def own(p): b = open(p + '/relief_own.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; return {x: (a, w, h) for x, a, w, h in struct.iter_unpack('<QIHH', b[8:8 + 16 * n])}
A, C = own(old), own(new)
per = 0
for x, (a, w, h) in A.items():
    if x not in C or C[x][1:] != (w, h): per += 1; continue
    p, q = fx[0], fx[1]; n = (C[x][0]); L = 4 + 2 * w * h
    if not np.array_equal(p[a:a + L], q[n:n + L]): per += 1
print('own bumps: old %d, new %d, of the old ones changed or missing: %d' % (len(A), len(C), per))
# anything new must come from the batches named on the command line
want = {int(r[c], 16) for b in B for r in csv.DictReader(open(b + '/list.csv')) for c in ('hash', 'hd_hash') if r[c]}
add = set(C) - set(A); print('added %d, of them not in the batches: %d' % (len(add), len(add - want)))
s = []
for x in add: a, w, h = C[x]; s.append(np.frombuffer(fx[1][a + 4:a + 4 + 2 * w * h].tobytes(), '<i2').astype(float).std() / 65534)
s = np.array(s); print('rms height step of the new ones: median %.4f, 95%% %.4f, max %.4f' % tuple(np.percentile(s, (50, 95, 100))))
# the game's own maps: nothing in the index may change except where the same heights are stored
r = [open(p + '/relief.bin', 'rb').read() for p in (old, new)]; n = struct.unpack_from('<I', r[0], 4)[0]; bad = 0
for i in range(n):
    o = 12 + 552 * i; e, f = r[0][o:o + 552], r[1][o:o + 552]
    if e[:20] + e[24:] != f[:20] + f[24:]: bad += 1; continue
    a, c = struct.unpack_from('<I', e, 20)[0], struct.unpack_from('<I', f, 20)[0]; w, h = struct.unpack_from('<HH', e, 8)
    if bool(a) != bool(c) or (a and not np.array_equal(fx[0][a:a + 4 + 2 * w * h], fx[1][c:c + 4 + 2 * w * h])): bad += 1
print('game maps: %d, changed %d' % (n, bad))
