"""Normal maps as the client would make them from HD height maps (Sobel, DXT3), and decoys that must not match.
Usage: fake_dumps.py <bumpaudit scratch> <out folder>"""
import sys, os, struct, glob, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); from build_index import sobel
b = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'relief.bin'), 'rb').read(); n, pb = struct.unpack_from('<II', b, 4); P = b[12 + 552 * n:]
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
def dxt3(c):  # c: h,w,3 floats 0..255; end points along the block's main axis, green weighted
    h, w = c.shape[:2]; B = c.reshape(h // 4, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3); W = np.array([.46, .85, .27]); Z = B * W
    m = Z.mean(1, keepdims=True); C = np.einsum('bij,bik->bjk', Z - m, Z - m); ax = np.linalg.eigh(C)[1][:, :, 2]; t = np.einsum('bij,bj->bi', Z - m, ax); q = np.array([31, 63, 31])
    e = [np.clip(np.round((m[:, 0] + ax * f[:, None]) / W * q / 255), 0, q).astype(int) for f in (t.max(1), t.min(1))]; v = [x[:, 0] << 11 | x[:, 1] << 5 | x[:, 2] for x in e]
    sw = v[0] < v[1]; e0 = np.where(sw[:, None], e[1], e[0]); e1 = np.where(sw[:, None], e[0], e[1]); v0, v1 = np.maximum(*v), np.minimum(*v)
    p0, p1 = e0 * 255 / q, e1 * 255 / q; pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1); i = (((B[:, :, None] - pal[:, None]) * W) ** 2).sum(-1).argmin(-1)
    o = np.zeros((len(B), 16), np.uint8); o[:, 8], o[:, 9], o[:, 10], o[:, 11] = v0 & 255, v0 >> 8, v1 & 255, v1 >> 8
    for k in range(4): o[:, 12 + k] = sum(i[:, k * 4 + j] << (2 * j) for j in range(4))
    return o.tobytes()
# height map -> the normal map picture the client would make of it (red = slope along v, green = slope along u)
def nm(H): su, sv = sobel(H); l = 1 / np.sqrt(su * su + sv * sv + 1); return (np.stack([-sv * l, -su * l, l], -1) * .5 + .5) * 255
# 14 maps an HD pack resized: these must be recognised
rng = np.random.default_rng(3); hd = []
for i in range(n):
    r = struct.unpack_from('<IIHHHHfI', b, 12 + 552 * i)
    if (r[2], r[3]) != (r[4], r[5]): hd.append((i, r))
pick = [hd[k] for k in rng.choice(len(hd), 14, False)]; j = 0
for i, r in pick:
    p = P[r[0]:P.index(b'\0', r[0])].decode('mbcs')
    with open(p, 'rb') as f: f.seek(r[1]); H = np.frombuffer(f.read(r[2] * r[3]), np.uint8).reshape(r[3], r[2]) / 255.
    open(os.path.join(out, 's1_a000%04x_%dx%d_f861165636_p%d_m1.bin' % (i, r[2], r[3], r[2] * 4)), 'wb').write(dxt3(nm(H)))
k = 0
# noise, smooth relief and tiles in four sizes: these must be refused
for w, h in ((256, 256), (512, 512), (128, 128), (512, 256)):
    for kind in range(3):
        if kind == 0: H = rng.random((h, w)) * .15          # noise
        elif kind == 1:                                       # smooth random relief
            F = np.fft.fft2(rng.standard_normal((h, w))); y, x = np.meshgrid(np.fft.fftfreq(h), np.fft.fftfreq(w), indexing='ij'); H = np.fft.ifft2(F / (.01 + np.hypot(y, x)) ** 1.6).real; H = (H - H.min()) / np.ptp(H) * .3
        else: H = ((np.arange(w)[None] // 16 % 2) ^ (np.arange(h)[:, None] // 16 % 2)) * .1 + rng.random((h, w)) * .01  # tiles
        open(os.path.join(out, 's1_d000%04x_%dx%d_f861165636_p%d_m1.bin' % (k, w, h, w * 4)), 'wb').write(dxt3(nm(H))); k += 1
print(len(pick), 'HD', k, 'decoys;', len(hd), 'resized HD maps listed')
