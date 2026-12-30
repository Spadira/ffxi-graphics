"""One zone's wall and ground textures, each with every height map of its name. Reads DATs only.
Usage: python zone_sheet.py <ROM\\1\\39.DAT> <out folder>   -> tex.npz, list.csv, sheet_N.png"""
import sys, os, csv, struct, numpy as np
from PIL import Image, ImageDraw
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'); sys.path.insert(0, os.path.join(R, 'remixshim')); sys.path.insert(0, os.path.join(R, 'relief'))
import remixcommon as rc, xxhash
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
dat, out = sys.argv[1], sys.argv[2]; os.makedirs(out, exist_ok=True)
# which textures of this DAT are walls and ground: from the texture table, so sky, water and effects never show up here
rows = [r for r in csv.DictReader(open(os.path.join(R, 'remixshim', 'remix_texture_classes_20261115.csv'), encoding='utf-8', errors='replace')) if r['dat'].replace('/', '\\') == dat and r['class'] == 'geometry']
names = {r['name'].strip(): r for r in rows}
# name -> picture and hashes. The hash is XXH3 of the bytes the client uploads, which is what the DLL sees at run time
def load(p):
    d = {}
    if not os.path.exists(p): return d
    b = open(p, 'rb').read()
    for i, t, off, size in rc.dat_sections(b):
        if t != 0x20: continue
        sec = b[off + 16:off + size]; n = sec[1:17].decode('latin-1').strip()
        if n not in names: continue
        try: im = rc.images(sec); up = rc.upload_image(sec, im)
        except Exception as e: print(n, e); continue
        if up: d[n] = (up[0], up[1], xxhash.xxh3_64_intdigest(rc.upload_bytes(up[1])), im)
    return d
g, h = load(os.path.join(G, dat)), load(os.path.join(HD, dat)); print('game', len(g), 'hd', len(h))
# the game height maps by texture name (relief.bin, build_index.py)
b = open(os.path.join(R, 'relief', 'relief.bin'), 'rb').read(); n, pb = struct.unpack_from('<II', b, 4); P = b[12 + 552 * n:]; maps = {}
for i in range(n):
    o = 12 + 552 * i; p, off, w, hh, vw, vh, rms, _ = struct.unpack_from('<IIHHHHfI', b, o)
    maps.setdefault(b[o + 32:o + 40].decode('latin-1').strip(), []).append((P[p:P.index(b'\0', p)].decode('mbcs'), off, w, hh, vw, vh, rms))
for n_, t in list(g.items())[:2]: print(n_, type(t[0]), getattr(t[1], 'shape', None), str(t[3])[:200])
W = csv.writer(open(os.path.join(out, 'list.csv'), 'w', newline='')); W.writerow('name w h hash hd_hash alpha maps'.split())
for n_ in names:
    a = g.get(n_); q = h.get(n_); m = maps.get(n_.split()[-1][-8:], [])
    print('%-18s %s game %s hd %s maps %s' % (n_, names[n_]['alpha_cov'], a and a[1].shape, q and q[1].shape, [(os.path.basename(os.path.dirname(x[0])) + '/' + os.path.basename(x[0]), 'HD' if 'XIPIVOT' in x[0].upper() else '', x[2:4], round(x[6], 3)) for x in m][:5]))
    W.writerow([n_, a and a[1].shape[1], a and a[1].shape[0], a and '%016X' % a[2], q and '%016X' % q[2], names[n_]['alpha_cov'], len(m)])
# pictures: HD colour | game height map (stretched) | the relief it gives, lit from the upper left at Strength 1
from build_index import sobel
def pix(t): im = t[3]; a = im['dxt'] if 'dxt' in im else im['pal'][::-1]; return a[..., [2, 1, 0, 3]].astype(np.float32)
def light(C, su, sv, L=(-.45, -.45, .77)):
    n = np.stack([-su, -sv, np.ones_like(su)], -1); n /= np.linalg.norm(n, axis=-1, keepdims=True); return np.clip(2 * (.55 * np.clip(n @ np.array(L), 0, 1) + .3)[..., None] * C, 0, 1)
save = {}; S = 250; cells = []; HF = sys.argv[3] if len(sys.argv) > 3 else r'21\96.DAT'
for k, n_ in enumerate(names):
    C = pix(h.get(n_) or g[n_]); m = [x for x in maps.get(n_.split()[-1][-8:], []) if x[0].upper().endswith(HF) and 'XIPIVOT' not in x[0].upper()]
    save['c' + str(k)] = C.astype(np.uint8); row = [C[..., :3]]
    if m:
        p, off, w, hh = m[0][:4]; f = open(p, 'rb'); f.seek(off); H = np.frombuffer(f.read(w * hh), np.uint8).reshape(hh, w) / 255.; save['h' + str(k)] = H.astype(np.float32)
        row.append(np.repeat(((H - H.min()) / max(np.ptp(H), 1e-6) * 255)[..., None], 3, -1)); su, sv = sobel(H); G_ = np.array(Image.fromarray(C[..., :3].astype(np.uint8)).resize((w, hh), 1)) / 255; row.append(light(G_, su, sv) * 255)
        lum = G_ @ [.299, .587, .114]; r = np.corrcoef(lum.ravel(), H.ravel())[0, 1] if H.std() > 0 else 0
    else: r = float('nan')
    print(k, n_, 'height follows brightness %.2f' % r)
    I = Image.new('RGB', (3 * S + 14, S + 16)); d = ImageDraw.Draw(I); d.text((3, 2), '%d %s' % (k, n_), fill='yellow')
    for j, x in enumerate(row):
        q = Image.fromarray(np.clip(x, 0, 255).astype(np.uint8)); s = S / max(q.size); I.paste(q.resize((max(1, int(q.size[0] * s)), max(1, int(q.size[1] * s))), 1), (j * (S + 4), 15))
    cells.append(I)
np.savez_compressed(os.path.join(out, 'tex.npz'), **save)
# ten textures a sheet
for i in range(0, len(cells), 10):
    c = cells[i:i + 10]; I = Image.new('RGB', (2 * cells[0].size[0], 5 * cells[0].size[1]))
    for j, x in enumerate(c): I.paste(x, (j % 2 * x.size[0], j // 2 * x.size[1]))
    I.save(os.path.join(out, 'sheet_%d.png' % (i // 10)))
