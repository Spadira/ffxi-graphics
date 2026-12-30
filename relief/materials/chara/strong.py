"""Mean surface step per texture in a package, a batch at a time: are new ones stronger than the approved sample? Usage: strong.py <pkg> <batch>..."""
import sys, csv, struct, numpy as np
fx = np.memmap(sys.argv[1] + '/relief_fix.bin', np.uint8, 'r'); b = open(sys.argv[1] + '/relief_own.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]
O = {x: (a, w, h) for x, a, w, h in struct.iter_unpack('<QIHH', b[8:8 + 16 * n])}
# one line per batch: median, 95% and strongest, with the four strongest by name
for B in sys.argv[2:]:
    s = []
    for r in csv.DictReader(open(B + '/list.csv')):
        x = int(r['hash'], 16)
        if x not in O: continue
        a, w, h = O[x]; H = np.frombuffer(fx[a + 4:a + 4 + 2 * w * h].tobytes(), '<i2').reshape(h, w) / 65534.
        gx = (np.roll(H, -1, 1) - np.roll(H, 1, 1)) / 2; gy = (np.roll(H, -1, 0) - np.roll(H, 1, 0)) / 2; s.append((float(np.sqrt((gx**2 + gy**2).mean())), r['name'].split()[-1]))
    s.sort(); v = np.array([q[0] for q in s]); print(B, len(v), 'median %.4f 95%% %.4f max %.4f' % tuple(np.percentile(v, (50, 95, 100))), '| strongest', [(q[1], round(q[0], 4)) for q in s[-4:]])
