"""The listed normal maps as the client makes them (Sobel, DXT3), for relieftest. Usage: dumps.py <package> <out folder> [<parts>]
With parts, map i goes to <out folder><i % parts>."""
import sys, os, struct, numpy as np
sys.path.insert(0, '..'); from build_index import sobel
# borrows the DXT3 encoder of fake_dumps.py without running the rest of it
src = open('../fake_dumps.py').read(); exec(src[src.index('def dxt3'):src.index('rng =')])
# only maps the package points at our heights are written
b = open(sys.argv[1] + '/relief.bin', 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; P = b[12 + 552 * n:]; out, parts = sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 0; k = 0
for i in range(n):
    p, off, w, h, _, _, _, fix = struct.unpack_from('<IIHHHHfI', b, 12 + 552 * i)
    if not fix: continue
    with open(P[p:P.index(b'\0', p)].decode('mbcs'), 'rb') as f: f.seek(off); H = np.frombuffer(f.read(w * h), np.uint8).reshape(h, w) / 255.
    nm_ = b[12 + 552 * i + 32:12 + 552 * i + 40].decode('latin-1').strip()
    o = out + (str(k % parts) if parts else ''); os.makedirs(o, exist_ok=True)
    open(o + '/s1_%08x_%dx%d_f861165636_p%d_m1_%s_%d.bin' % (0xb0000000 + i, w, h, w * 4, nm_, fix), 'wb').write(dxt3(nm(H))); k += 1
print(k)
