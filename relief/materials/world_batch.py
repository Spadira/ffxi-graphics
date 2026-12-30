"""One batch of world textures (world/batches.txt) in the same form as zones_sheet.py, plus sheets of one picture per group.
Usage: world_batch.py <batch> -> world/<batch>/tex.npz, list.csv (extra columns: rep = whose list line it follows), sheet_N.png
Names are <number in groups.csv>_<name>. Write world/<batch>.txt for the names on the sheets only; expand.py adds the copies."""
import sys, os, csv, struct, glob, collections, numpy as np
from PIL import Image, ImageDraw
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'); sys.path[:0] = [os.path.join(R, 'remixshim')]
import remixcommon as rc, xxhash
from matbump import sobel, rms
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
B = [(l.split(':')[0].strip(), {x.strip() for x in l.split(':', 1)[1].split(';')}) for l in open('world/batches.txt') if ':' in l and l[0] != '#']; me = sys.argv[1]; out = 'world/' + me; os.makedirs(out, exist_ok=True)
gr = collections.OrderedDict()
for i, r in enumerate(csv.DictReader(open('world/groups.csv', encoding='utf-8'))): r['id'] = '%d_%s' % (i, r['short']); gr.setdefault(r['group'], []).append(r)
# which batch a group belongs to: w00 if a finished list covers it, else the first batch that names one of its zones
def owner(v):
    if v[0]['listed']: return 'w00'
    z = {l for r in v for l in r['zones'].split('|')}; return next((b for b, s in B if z & s), None)
mine = [v for v in gr.values() if owner(v) == me]; need = {r['hash']: (r, v[0]) for v in mine for r in v if not (me == 'w00' and r['hash'] == v[0]['hash'])}
# a zone file to read each texture from, one with an HD version if there is any
where = {}
for p in glob.glob('world/part_*.csv'):
    for r in csv.DictReader(open(p, encoding='utf-8')):
        if r['hash'] in need and (r['hash'] not in where or r['hd'] and not where[r['hash']]['hd']): where[r['hash']] = r
bydat = collections.defaultdict(list)
for h, r in where.items(): bydat[r['dat']].append((r['name'], h))
# the named pictures of one DAT, as RGBA
def pic(root, dat, names):
    p = os.path.join(root, dat); d = {}
    if not os.path.exists(p): return d
    b = open(p, 'rb').read()
    for i, t, off, size in rc.dat_sections(b):
        if t != 0x20: continue
        s = b[off + 16:off + size]; n = s[1:17].decode('latin-1').strip()
        if n in names: im = rc.images(s); d[n] = (im['dxt'] if 'dxt' in im else im['pal'][::-1])[..., [2, 1, 0, 3]]
    return d
# the game's own height maps by (name, w, h)
b = open(os.path.join(R, 'relief', 'relief.bin'), 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; P = b[12 + 552 * n:]; maps = {}
for i in range(n):
    o = 12 + 552 * i; p, off, w, h = struct.unpack_from('<IIHH', b, o); path = P[p:P.index(b'\0', p)].decode('mbcs')
    if 'XIPIVOT' not in path.upper(): maps.setdefault((b[o + 32:o + 40].decode('latin-1').strip(), w, h), []).append((path, off))
C = {}
for d, L in bydat.items():
    nm = {x for x, _ in L}; g, q = pic(G, d, nm), pic(HD, d, nm)
    for x, h in L: C[h] = (g[x], q.get(x))
# pick the height map that follows the picture best, as in zones_sheet.py
save = {}; rows = []; show = []
for h, (r, rep) in need.items():
    k = len(rows); g, q = C[h]; H_, W_ = g.shape[:2]; lum = g[..., :3] @ np.array([.299, .587, .114]); best, H, src = 0, None, ''
    for path, off in maps.get((r['short'], W_, H_), []):
        with open(path, 'rb') as f: f.seek(off); m = np.frombuffer(f.read(W_ * H_), np.uint8).reshape(H_, W_) / 255.
        c = np.corrcoef(m.ravel(), lum.ravel())[0, 1] if m.std() > 0 and lum.std() > 0 else 0
        if c > best: best, H, src = c, m, path[-10:]
    save['c%d' % k] = q if q is not None else g
    if best > .3: save['h%d' % k] = H.astype(np.float32)
    rows.append([r['id'], W_, H_, h, r['hd'], '%.2f' % best, src if best > .3 else '', rep['listed'] or rep['id']])
    if r is rep: show.append(k)
np.savez(out + '/tex.npz', **save); w = csv.writer(open(out + '/list.csv', 'w', newline='')); w.writerow('name w h hash hd_hash fit map rep'.split()); w.writerows(rows)
# the sheets: 5 x 4 pictures with a grid in sixteenths, the unit the lists use; * = the game has a height map
S = 292; X, Y = 5, 4; cells = []
for k in show:
    I = Image.new('RGB', (S + 20, S + 26)); d = ImageDraw.Draw(I); d.text((2, 0), rows[k][0] + (' *' if 'h%d' % k in save else ''), fill='yellow'); x = Image.fromarray(save['c%d' % k][..., :3]); s = S / max(x.size); w, h = int(x.size[0] * s), int(x.size[1] * s); I.paste(x.resize((w, h), 1), (16, 24))
    for i in range(0, 17, 2):
        c = (255, 0, 255) if i % 4 == 0 else (0, 170, 170); d.line((16 + w * i / 16, 24, 16 + w * i / 16, 24 + h), fill=c); d.line((16, 24 + h * i / 16, 16 + w, 24 + h * i / 16), fill=c)
        if i < 16: d.text((16 + w * i / 16, 12), str(i), fill='white'); d.text((2, 24 + h * i / 16), str(i), fill='white')
    cells.append(I)
for i in range(0, len(cells), X * Y):
    I = Image.new('RGB', (X * cells[0].size[0], Y * cells[0].size[1])); [I.paste(x, (j % X * x.size[0], j // X * x.size[1])) for j, x in enumerate(cells[i:i + X * Y])]; I.save(out + '/sheet_%02d.png' % (i // (X * Y)))
print(me, 'pictures to list', len(show), 'textures', len(rows), 'with game map', sum('h%d' % k in save for k in range(len(rows))), 'zone files read', len(bydat))
