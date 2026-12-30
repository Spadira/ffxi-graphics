"""A listed texture as world/dds/<name>.dds, for the test of our own bumps. Reads the game's files only. Usage: python own_dds.py <batch>:<name>..."""
import csv, glob, struct, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'remixshim')); import remixcommon as rc, xxhash
G = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI'); HD = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')
# where every indexed texture lives
P = [r for p in glob.glob('world/part_*.csv') + ['chara/index.csv'] for r in csv.DictReader(open(p, encoding='utf-8'))]
# looks for a block of DXT1 or DXT3 data with exactly the listed hash, the HD file first
def find(r):
    for q in P:
        if q['hash'] != r['hash']: continue
        for root, h in ((HD, r['hd_hash']), (G, r['hash'])):
            f = os.path.join(root, q['dat'].lstrip('\\'))
            if not h or not os.path.exists(f): continue
            d = open(f, 'rb').read()
            for i, t, off, size in rc.dat_sections(d):
                s = d[off + 16:off + size]
                if t != 0x20 or s[1:17].decode('latin-1').strip() != q['name']: continue
                w, hh = struct.unpack_from('<II', s, 21)
                for cc in (b'DXT1', b'DXT3'):
                    n0 = w * hh // (2 if cc == b'DXT1' else 1)
                    for o in range(57, 90):
                        if len(s) >= o + n0 and xxhash.xxh3_64_intdigest(s[o:o + n0]) == int(h, 16):
                            return w, hh, cc, b'DDS ' + struct.pack('<7I', 124, 0x81007, hh, w, n0, 0, 1) + b'\0' * 44 + struct.pack('<2I4s5I', 32, 4, cc, 0, 0, 0, 0, 0) + struct.pack('<5I', 0x1000, 0, 0, 0, 0) + s[o:o + n0]
for a in sys.argv[1:]:
    b, n = a.split(':'); x = find([r for r in csv.DictReader(open((b if '/' in b else 'world/' + b) + '/list.csv')) if r['name'] == n][0])
    if x: open('world/dds/%s.dds' % n, 'wb').write(x[3])
    print(n, x[:3] if x else 'not found')
