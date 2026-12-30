"""One batch of gear, character and monster textures in the form of world_batch.py. Usage: python chara/batch.py <batch> <file with one group hash (rep) per line>
Names are <row in chara/groups.csv>_<name>: never rerun index.py in a way that changes the order. No game height maps here, so all of it is bumps of our own."""
import sys, os, csv, collections, numpy as np
from PIL import Image, ImageDraw
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]; from index import read, G, HD
me, want = sys.argv[1], [l.strip() for l in open(sys.argv[2]) if l.strip()]; out = 'chara/' + me; os.makedirs(out, exist_ok=True)
GR = list(csv.DictReader(open('chara/groups.csv', encoding='utf-8'))); hd = {}; where = {}
for r in csv.DictReader(open('chara/index.csv', encoding='utf-8')):
    if r['hash'] not in where or r['hd'] and not where[r['hash']]['hd']: where[r['hash']] = r
for i, r in enumerate(GR): r['id'] = '%d_%s' % (i, r['name'].split()[-1][-8:].replace(':', '-').replace(';', '-'))
# by: the picture that stands for a group -> all its copies
by = collections.defaultdict(list); [by[r['rep']].append(r) for r in GR]; id_ = {r['hash']: r['id'] for r in GR}
save = {}; rows = []; show = []; files = {}
for rep in want:
    for r in sorted(by[rep], key=lambda r: r['hash'] != rep):
        w = where[r['hash']]; d = w['dat']
        if d not in files: nm = {x['name'] for x in where.values() if x['dat'] == d}; files[d] = read(os.path.join(G, d), nm), read(os.path.join(HD, d), nm)
        g, q = files[d]; k = len(rows); a = (q if w['name'] in q else g)[w['name']][0]; save['c%d' % k] = a[..., [2, 1, 0, 3]]
        rows.append([r['id'], r['w'], r['h'], r['hash'], w['hd'], '0.00', '', id_[rep]])
        if r['hash'] == rep: show.append((k, r))
np.savez(out + '/tex.npz', **save); w = csv.writer(open(out + '/list.csv', 'w', newline='')); w.writerow('name w h hash hd_hash fit map rep'.split()); w.writerows(rows)
# the sheets: 5 x 4 pictures with a grid in sixteenths
S = 292; X, Y = 5, 4; cells = []
for k, r in show:
    I = Image.new('RGB', (S + 20, S + 26)); d = ImageDraw.Draw(I); d.text((2, 0), rows[k][0] + '  ' + (r['group'] + ' ' + r['label'])[:34].encode('ascii', 'replace').decode(), fill='yellow'); x = Image.fromarray(save['c%d' % k][..., :3].astype(np.uint8)); s = S / max(x.size); a, b = int(x.size[0] * s), int(x.size[1] * s); I.paste(x.resize((a, b), 1), (16, 24))
    for i in range(0, 17, 2):
        c = (255, 0, 255) if i % 4 == 0 else (0, 170, 170); d.line((16 + a * i / 16, 24, 16 + a * i / 16, 24 + b), fill=c); d.line((16, 24 + b * i / 16, 16 + a, 24 + b * i / 16), fill=c)
        if i < 16: d.text((16 + a * i / 16, 12), str(i), fill='white'); d.text((2, 24 + b * i / 16), str(i), fill='white')
    cells.append(I)
for i in range(0, len(cells), X * Y):
    I = Image.new('RGB', (X * cells[0].size[0], Y * cells[0].size[1])); [I.paste(x, (j % X * x.size[0], j // X * x.size[1])) for j, x in enumerate(cells[i:i + X * Y])]; I.save(out + '/sheet_%02d.png' % (i // (X * Y)))
print(me, 'pictures', len(show), 'textures', len(rows), 'sheets', (len(cells) + X * Y - 1) // (X * Y))
