"""Every zone file's wall and ground textures: hashes, sizes and a small picture, without keeping the big ones.
Usage: world_index.py <part> <parts>  -> world/part_<n>.npz (thumb: n,32,32,3) and world/part_<n>.csv"""
import sys, os, csv, struct, numpy as np
from PIL import Image
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'); sys.path[:0] = [os.path.join(R, 'remixshim')]
import remixcommon as rc, xxhash
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
part, parts = int(sys.argv[1]), int(sys.argv[2]); C = {}
for r in csv.DictReader(open(os.path.join(R, 'remixshim', 'remix_texture_classes_20261115.csv'), encoding='utf-8', errors='replace')):
    if r['dat_kind'] == 'zone' and r['class'] == 'geometry': C.setdefault(r['dat'].replace('/', '\\'), [r['viewer_label'], set()])[1].add(r['name'].strip())
# the texture sections (type 0x20) of a DAT that carry one of these names
def secs(p, names):
    if not os.path.exists(p): return
    b = open(p, 'rb').read()
    for i, t, off, size in rc.dat_sections(b):
        if t != 0x20: continue
        s = b[off + 16:off + size]; n = s[1:17].decode('latin-1').strip()
        if n in names: yield n, s
seen = {}; rows = []; T = []
# one section -> (picture, hash of the uploaded bytes)
def one(s):
    im = rc.images(s); up = rc.upload_image(s, im)
    if not up: return None
    a = im['dxt'] if 'dxt' in im else im['pal'][::-1]; return a, xxhash.xxh3_64_intdigest(rc.upload_bytes(up[1]))
# every <parts>th zone file, so several copies of this script can share the work
for d in sorted(C)[part::parts]:
    g = {}; q = {}
    for n, s in secs(os.path.join(G, d), C[d][1]):
        x = one(s)
        if x: g[n] = x
    for n, s in secs(os.path.join(HD, d), C[d][1]):
        x = one(s)
        if x: q[n] = x[1]
    for n, (a, h) in g.items():
        k = seen.get(h)
        if k is None: k = seen[h] = len(T); T.append(np.array(Image.fromarray(a[..., [2, 1, 0]].astype(np.uint8)).resize((32, 32), Image.BOX)))
        rows.append([d, C[d][0], n.split()[-1][-8:], n, a.shape[1], a.shape[0], '%016X' % h, '%016X' % q[n] if n in q else '', k])
np.savez_compressed('world/part_%d.npz' % part, t=np.array(T)); w = csv.writer(open('world/part_%d.csv' % part, 'w', newline='', encoding='utf-8')); w.writerow('dat label short name w h hash hd k'.split()); w.writerows(rows); print(part, len(rows), len(T))
