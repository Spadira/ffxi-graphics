"""Several zones' wall and ground textures at once, equal pictures once, each with the game height map that fits it.
Usage: python zones_sheet.py <out folder> <ROM\\1\\20.DAT> [more]   -> tex.npz (cN colour, hN heights, gN game colour), list.csv, sheet_N.png
Same columns as zone_sheet.py's list.csv, 'name' made unique as <dat number>_<name>; build_fix.py reads both."""
import sys, os, csv, struct, numpy as np
from PIL import Image, ImageDraw
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'); sys.path[:0] = [os.path.join(R, 'remixshim'), os.path.join(R, 'relief')]
import remixcommon as rc, xxhash
from matbump import shrink, sobel, rms
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
out, dats = sys.argv[1], sys.argv[2:]; os.makedirs(out, exist_ok=True)
# C: zone file -> its wall and ground textures
C = {}
for r in csv.DictReader(open(os.path.join(R, 'remixshim', 'remix_texture_classes_20261115.csv'), encoding='utf-8', errors='replace')):
    d = r['dat'].replace('/', '\\')
    if d in dats and r['class'] == 'geometry': C.setdefault(d, []).append(r['name'].strip())
# name -> (picture as RGBA, XXH3 of the uploaded bytes)
def load(p, names):
    d = {}
    if not os.path.exists(p): return d
    b = open(p, 'rb').read()
    for i, t, off, size in rc.dat_sections(b):
        if t != 0x20: continue
        sec = b[off + 16:off + size]; n = sec[1:17].decode('latin-1').strip()
        if n not in names: continue
        im = rc.images(sec); up = rc.upload_image(sec, im)
        if up: a = im['dxt'] if 'dxt' in im else im['pal'][::-1]; d[n] = (a[..., [2, 1, 0, 3]], xxhash.xxh3_64_intdigest(rc.upload_bytes(up[1])))
    return d
# the game's own height maps by (name, w, h); overlay copies are left out
b = open(os.path.join(R, 'relief', 'relief.bin'), 'rb').read(); n = struct.unpack_from('<I', b, 4)[0]; P = b[12 + 552 * n:]; maps = {}
for i in range(n):
    o = 12 + 552 * i; p, off, w, h = struct.unpack_from('<IIHH', b, o); path = P[p:P.index(b'\0', p)].decode('mbcs')
    if 'XIPIVOT' not in path.upper(): maps.setdefault((b[o + 32:o + 40].decode('latin-1').strip(), w, h), []).append((path, off))
# names repeat between zones with other pictures, so of the maps with this name the one that follows the picture's brightness best is taken (over 0.3)
save = {}; rows = []; seen = {}
for d in dats:
    g, h = load(os.path.join(G, d), C[d]), load(os.path.join(HD, d), C[d]); tag = os.path.splitext(d.split('\\')[-1])[0]
    for nm in C[d]:
        if nm not in g: print('not read', d, nm); continue
        a = g[nm]; q = h.get(nm); key = (a[1], q and q[1])
        if key in seen: seen[key].append(tag); continue
        k = len(rows); short = nm.split()[-1][-8:]; H = None; best = 0; src = ''; H_, W_ = a[0].shape[:2]; lum = a[0][..., :3] @ np.array([.299, .587, .114])
        for path, off in maps.get((short, W_, H_), []):
            f = open(path, 'rb'); f.seek(off); m = np.frombuffer(f.read(W_ * H_), np.uint8).reshape(H_, W_) / 255.; c = np.corrcoef(m.ravel(), lum.ravel())[0, 1] if m.std() > 0 and lum.std() > 0 else 0
            if c > best: best, H, src = c, m, path[-10:]
        seen[key] = [tag]; ok = best > .3; save['c%d' % k] = q[0] if q else a[0]
        if ok: save['h%d' % k] = H.astype(np.float32)
        rows.append([tag + '_' + short, W_, H_, '%016X' % a[1], q and '%016X' % q[1], '%.2f' % best, src if ok else ''])
        print('%3d %-14s %dx%d hd %s map %-10s fit %.2f of %d same-name %s' % (k, rows[-1][0], W_, H_, q and q[0].shape[:2][::-1], src if ok else '-', best, len(maps.get((short, W_, H_), [])), 'slope %.3f' % rms(*sobel(H)) if ok else ''))
np.savez_compressed(os.path.join(out, 'tex.npz'), **save); W = csv.writer(open(os.path.join(out, 'list.csv'), 'w', newline='')); W.writerow('name w h hash hd_hash fit map'.split()); W.writerows(rows)
print('shared pictures:', {k[0]: v for k, v in seen.items() if len(v) > 1} and sum(len(v) - 1 for v in seen.values()))
S = 376; cells = []   # colour with a 16-part grid; * = the game has a height map for it
for k, r in enumerate(rows):
    I = Image.new('RGB', (S + 20, S + 28)); d = ImageDraw.Draw(I); d.text((3, 1), '%d %s%s' % (k, r[0], ' *' if 'h%d' % k in save else ''), fill='yellow'); x = Image.fromarray(save['c%d' % k][..., :3]); s = S / max(x.size); w, h = int(x.size[0] * s), int(x.size[1] * s); I.paste(x.resize((w, h), 1), (16, 26))
    for i in range(17):
        c = (255, 0, 255) if i % 4 == 0 else (0, 170, 170)
        if i % 2 == 0: d.line((16 + w * i / 16, 26, 16 + w * i / 16, 26 + h), fill=c); d.line((16, 26 + h * i / 16, 16 + w, 26 + h * i / 16), fill=c)
        if i < 16 and (w > 250 or i % 2 == 0): d.text((16 + w * i / 16, 14), str(i), fill='white')
        if i < 16 and (h > 170 or i % 2 == 0): d.text((1, 26 + h * i / 16), str(i), fill='white')
    cells.append(I)
for i in range(0, len(cells), 12):
    I = Image.new('RGB', (4 * cells[0].size[0], 3 * cells[0].size[1])); [I.paste(x, (j % 4 * x.size[0], j // 4 * x.size[1])) for j, x in enumerate(cells[i:i + 12])]; I.save(os.path.join(out, 'sheet_%02d.png' % (i // 12)))
