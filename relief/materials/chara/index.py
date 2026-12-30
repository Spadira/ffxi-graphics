"""Every gear, character and monster texture: hashes (game's and HD), size, small picture. Then groups: one picture whatever its tint or size.
Usage: python chara/index.py -> chara/index.csv, chara/thumbs.npz, chara/groups.csv"""
import sys, os, csv, collections, numpy as np
from concurrent.futures import ProcessPoolExecutor
from PIL import Image
SHIM = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'remixshim'); sys.path.insert(0, SHIM); import remixcommon as rc, xxhash
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
# name -> (picture, hash of the uploaded bytes) for the named textures of one DAT
def read(p, names):
    d = {}
    if not os.path.exists(p): return d
    b = open(p, 'rb').read()
    for i, t, off, size in rc.dat_sections(b):
        if t != 0x20: continue
        s = b[off + 16:off + size]; n = s[1:17].decode('latin-1').strip()
        if n not in names or n in d: continue
        im = rc.images(s); up = rc.upload_image(s, im)
        if up: a = im['dxt'] if 'dxt' in im else im['pal'][::-1]; d[n] = a, xxhash.xxh3_64_intdigest(rc.upload_bytes(up[1]))
    return d
# one worker: a list of DATs
def job(L):
    out = []; seen = {}
    for dat, kind, group, label, names in L:
        try: g, q = read(os.path.join(G, dat), names), read(os.path.join(HD, dat), names)
        except Exception as e: print('error', dat, repr(e)[:80], flush=True); continue
        for n, (a, h) in g.items():
            t = None
            if h not in seen: seen[h] = 1; t = np.array(Image.fromarray(a[..., [2, 1, 0]].astype(np.uint8)).resize((32, 32), Image.BOX))
            out.append(([dat, kind, group, label, n, a.shape[1], a.shape[0], '%016X' % h, '%016X' % q[n][1] if n in q else ''], t))
    return out
def main():
    C = {}
    for r in csv.DictReader(open(os.path.join(SHIM, 'remix_texture_classes_20261115.csv'), encoding='utf-8', errors='replace')):
        if r['dat_kind'] in ('equipment', 'character') and r['class'] == 'geometry': C.setdefault(r['dat'].replace('/', '\\'), [r['dat_kind'], r['viewer_group'], r['viewer_label'], set()])[3].add(r['name'].strip())
    J = [(d, *v) for d, v in sorted(C.items())]; rows = []; U = {}; T = []
    with ProcessPoolExecutor(14) as p:
        for x in p.map(job, [J[i:i + 60] for i in range(0, len(J), 60)]):
            for r, t in x:
                rows.append(r)
                if r[7] not in U and t is not None: U[r[7]] = len(T); T.append(t)
    w = csv.writer(open('chara/index.csv', 'w', newline='', encoding='utf-8')); w.writerow('dat kind group label name w h hash hd'.split()); w.writerows(rows); T = np.array(T); np.savez_compressed('chara/thumbs.npz', t=T, h=np.array(list(U)))
    print('uses', len(rows), 'textures', len(U), 'with HD', len({r[7] for r in rows if r[8]}))
    use = collections.Counter(r[7] for r in rows); inf = {}
    for r in rows: inf.setdefault(r[7], r)
    # one picture whatever its tint: brightness only, average out, contrast evened; same shape and over 0.97 alike = a copy
    lum = T.astype(np.float32) @ np.array([.299, .587, .114], np.float32); f = lum.reshape(len(T), -1); sd = f.std(1); f = (f - f.mean(1, keepdims=True)) / np.maximum(sd, 1e-3)[:, None] / 32
    K = list(U); A = collections.defaultdict(list)
    for i, k in enumerate(K): A[round(np.log2(int(inf[k][5]) / int(inf[k][6])), 2)].append(i)
    rep = {}
    for L in A.values():
        L.sort(key=lambda i: -use[K[i]]); R = np.zeros((len(L), 1024), np.float32); ids = []
        for i in L:
            c = R[:len(ids)] @ f[i] if ids and sd[i] > 1.5 else np.zeros(0); j = int(c.argmax()) if len(c) and c.max() > .97 else -1
            if j < 0: R[len(ids)] = f[i]; ids.append(i); rep[i] = i
            else: rep[i] = ids[j]
    w = csv.writer(open('chara/groups.csv', 'w', newline='', encoding='utf-8')); w.writerow('hash kind group label name w h uses rep'.split())
    for i, k in enumerate(K): r = inf[k]; w.writerow([k, r[1], r[2], r[3], r[4], r[5], r[6], use[k], K[rep[i]]])
    P = {i for i in rep.values()}; print('pictures', len(P), collections.Counter(inf[K[i]][1] for i in P)); print(collections.Counter((inf[K[i]][1], inf[K[i]][2]) for i in P).most_common(40)); print('sizes', collections.Counter((inf[K[i]][5], inf[K[i]][6]) for i in P).most_common(8))
if __name__ == '__main__': main()
