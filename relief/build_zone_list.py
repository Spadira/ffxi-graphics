"""Textures that belong to zone geometry only, by the XXH3 of their level 0 (what [Bump] Extend may give relief).
From the texture class table of the RTX project, plus the same zone DATs in an overlay folder (HD textures).
Usage: python build_zone_list.py <classes.csv> <out.bin> [<overlay folder>]   Output: sorted little-endian u64 hashes."""
import csv, os, struct, sys, concurrent.futures as cf
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'remixshim'))
# a texture counts only when every use of it is zone geometry: shared with characters or effects = left alone
KEEP = ('zone', 'geometry')
# the hashes of the named textures in one overlay DAT
def one(a):
    import chainids
    p, names = a; out = []
    try: rows = chainids.dat_sections(open(p, 'rb').read())
    except Exception: return p, out
    b = open(p, 'rb').read()
    import remixcommon, xxhash
    for i, t, off, size in rows:
        if t != 0x20: continue
        sec = b[off + 16:off + size]; name = sec[1:17].decode('latin-1', 'replace').strip()
        if name not in names: continue
        try:
            up = remixcommon.upload_image(sec, remixcommon.images(sec))
            if up: out.append(xxhash.xxh3_64_intdigest(remixcommon.upload_bytes(up[1])))
        except Exception: pass
    return p, out
def main():
    kinds = {}; names = {}
    for r in csv.DictReader(open(sys.argv[1], encoding='utf-8', errors='replace')):
        h = int(r['remix_hash'], 16); k = (r['dat_kind'], r['class']); kinds.setdefault(h, set()).add(k)
        if k == KEEP: names.setdefault(r['dat'], set()).add(r['name'].strip())
    good = {h for h, k in kinds.items() if k == {KEEP}}; n0 = len(good); hd = 0; files = 0
    if len(sys.argv) > 3:
        J = [(os.path.join(sys.argv[3], d), n) for d, n in names.items() if os.path.exists(os.path.join(sys.argv[3], d))]
        with cf.ProcessPoolExecutor(8) as ex:
            for p, o in ex.map(one, J): files += 1; hd += len(o); good.update(h for h in o if h not in kinds)
    L = sorted(good); open(sys.argv[2], 'wb').write(struct.pack('<%dQ' % len(L), *L))
    print(n0, 'game,', files, 'overlay zone files,', hd, 'overlay textures,', len(L), 'in all')
if __name__ == '__main__': main()
