"""Heights made from the material lists, in the form relief.inc reads. Usage: python build_fix.py <out folder> <zone> [<zone>...]
A zone is a folder with tex.npz and list.csv (zone_sheet.py, zones_sheet.py) and <zone>.txt beside it.
Writes relief_fix.bin  "RFX1", then per map: u16 w, h, int16 heights (1 = 0.5 / 32767)
       relief.bin      a copy whose entries point there where the game's height map is one of ours: same name in the list and the
                       zone's own heights (correlation over 0.95), so other zones' textures of the same name are left alone
       relief_own.bin  "ROW1", u32 n, then n x { u64 XXH3 of level 0, u32 place, u16 w, h }: textures without a game map
       relief_zone.bin a copy without the textures that are 'none' all over"""
import sys, os, re, csv, struct, warnings, numpy as np
from concurrent.futures import ProcessPoolExecutor
from matbump import *
# textures per job for the worker processes
STEP = 40
# one record of relief_fix.bin
pack = lambda D, w, h: struct.pack('<HH', w, h) + np.clip(np.round(D * 65534), -32767, 32767).astype('<i2').tobytes()


def part(job):
    """The heights of up to STEP textures of a zone: {(zone, row): (record for relief_fix.bin, heights and areas where the game has a map)}"""
    zn, lo = job; z = np.load(os.path.join(zn, 'tex.npz')); S = spec(zn + ('_all.txt' if os.path.exists(zn + '_all.txt') else '.txt')); d = {}
    for k, r in list(enumerate(csv.DictReader(open(os.path.join(zn, 'list.csv')))))[lo:lo + STEP]:
        n = r['name'].split()[-1]; has = 'h%d' % k in z
        if not has and all(m == 'none' for m, _ in S[n]): continue
        w, h = z['h%d' % k].shape[::-1] if has else (int(r['w']), int(r['h']))
        with warnings.catch_warnings(record=True) as W:
            warnings.simplefilter('always'); D, L = heights(shrink(z['c%d' % k], w, h), S[n])
            if has and zn != 'rulude': D = quiet(D, L, z['h%d' % k].astype(float))  # Ru'Lude stays as the user knows it
            if not has and re.match(r'world/(?!w00|t\d)|chara/', zn) and not (zn.startswith('chara/') and os.environ.get('CHARA_FULL')): D = typical(D, L)  # the zones installed before this limit keep their look
        if W or not np.isfinite(D).all(): print('note', zn, n, S[n], 'not finite' if not np.isfinite(D).all() else 'finite', flush=True)
        if zn.startswith('chara/'): D = D * float(os.environ.get('CHARA_GAIN', 4))  # the player's Strength is set for walls and shows nothing on gear; x4 is the user's choice (12-27)
        d[zn, k] = pack(D, w, h), (D.astype(np.float64), L) if has else None  # without a game map the record is all that is needed
    return d


def main():
    R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'); out, zones = sys.argv[1], sys.argv[2:]; os.makedirs(out, exist_ok=True)
    fix = open(os.path.join(out, 'relief_fix.bin'), 'wb'); fix.write(b'RFX1'); T = {}; full = {}; soft = {}; none = set(); own = {}
    jobs = [(zn, lo) for zn in zones for lo in range(0, sum(1 for _ in csv.DictReader(open(os.path.join(zn, 'list.csv')))), STEP)]; made = {}
    # The slow part, in blocks of textures. A few blocks at a time and straight to the file: all of them held at once ran the PC out of memory (12-28)
    pool = ProcessPoolExecutor(int(os.environ.get('BUILD_WORKERS', 4))); ahead = []; todo = iter(jobs)
    def take(key):
        while key not in made:
            while len(ahead) < 6 and (j := next(todo, None)): ahead.append(pool.submit(part, j))
            made.update(ahead.pop(0).result())
        return made.pop(key)
    # 1. write every listed texture once and note where it went
    for zn in zones:
        z = np.load(os.path.join(zn, 'tex.npz')); S = spec(zn + ('_all.txt' if os.path.exists(zn + '_all.txt') else '.txt')); rows = list(csv.DictReader(open(os.path.join(zn, 'list.csv')))); assert {r['name'].split()[-1] for r in rows} == set(S)
        for k, r in enumerate(rows):
            n = r['name'].split()[-1]; hs = {int(r[c], 16) for c in ('hash', 'hd_hash') if r[c]}; flat = all(m == 'none' for m, _ in S[n]); has = 'h%d' % k in z
            if flat: none |= hs
            if flat and not has: continue
            w, h = z['h%d' % k].shape[::-1] if has else (int(r['w']), int(r['h'])); raw, DL = take((zn, k)); at = fix.tell(); fix.write(raw)
            if has: T.setdefault((re.sub(r'^\d+_', '', n)[-8:], w, h), []).append((z['h%d' % k], at)); full[at] = (*DL, zn)
            else:
                for x in hs: own.setdefault(x, (at, w, h)) if zn.startswith('chara/') else own.__setitem__(x, (at, w, h))  # a texture zones use too keeps the zone's bumps
    # 2. point the index at our heights, for each of the game's maps that is really this picture
    pool.shutdown(); b = bytearray(open(os.path.join(R, 'relief.bin'), 'rb').read()); n = struct.unpack_from('<I', b, 4)[0]; P = bytes(b[12 + 552 * n:]); done = 0; left = 0
    for i in range(n):
        o = 12 + 552 * i; p, off, w, h = struct.unpack_from('<IIHH', b, o); c = T.get((bytes(b[o + 32:o + 40]).decode('latin-1').strip(), w, h))
        if not c: continue
        with open(P[p:P.index(b'\0', p)].decode('mbcs'), 'rb') as f: f.seek(off); H = np.frombuffer(f.read(w * h), np.uint8).astype(float)
        q, at = max(((round(np.corrcoef(H, m.ravel())[0, 1], 3) if H.std() > 0 and m.std() > 0 else 0, -a) for m, a in c)); at = -at  # equal matches: the first zone named wins
        if q > .95:  # the game keeps softer copies of some maps in other zones: ours is held to each copy's own strength
            D, L, zn = full[at]; E = D if zn == 'rulude' else quiet(D, L, H.reshape(h, w) / 255.)
            if abs(E - D).max() > .02 * abs(D).max():
                raw = pack(E, w, h)
                if raw not in soft: soft[raw] = fix.tell(); fix.write(raw)
                at = soft[raw]
            struct.pack_into('<I', b, o + 20, at); done += 1
        else: left += 1
    # 3. the smaller files: textures that stay flat leave the zone list, our own bumps get their table
    Z = np.frombuffer(open(os.path.join(R, 'relief_zone.bin'), 'rb').read(), '<u8'); keep = Z[~np.isin(Z, np.array(sorted(none), np.uint64))]
    W = lambda f, d: open(os.path.join(out, f), 'wb').write(d)
    size = fix.tell(); fix.close(); W('relief.bin', b); W('relief_zone.bin', keep.astype('<u8').tobytes()); W('relief_own.bin', b'ROW1' + struct.pack('<I', len(own)) + b''.join(struct.pack('<QIHH', x, *own[x]) for x in sorted(own)))
    print('game maps: %d textures, %d maps pointed at ours, %d of the same name left alone | without: %d hashes with our own bumps | %d flat hashes | %d softer copies | %d KB' % (sum(map(len, T.values())), done, left, len(own), len(none), len(soft), size // 1024))


if __name__ == '__main__': main()
