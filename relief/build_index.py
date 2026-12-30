"""Index of FFXI's height maps (DAT chunk 0x5D, "bump    <name>") for the chain's [Bump] Relief (d3d9bias/relief.inc).
The client turns each height map into a DXT3 normal map; at run time the chain recognises that texture by its
content (512 sampled slopes, below) and rebuilds the relief from the original heights instead.
Reads the DATs only. Usage: python -I build_index.py <out.bin> <folder> [<folder>...]   (game folder first, overlays after)
File: "RLF1", u32 entries, u32 path bytes; entries of 552 bytes; path text (NUL separated, absolute).
Entry: u32 path offset, u32 heights offset in the DAT, u16 w, h, u16 w, h of the game's own map of that name, float rms slope
of that map, u32 0, char name[16], int8 sig[512] (16 x 16 points of normal.y (d/du), then of normal.x (d/dv), x 127 x 3)."""
import os, struct, sys, time, concurrent.futures as cf, numpy as np

def sobel(h):  # full 1-2-1 sums, wrapping, as the client makes them; heights 0..1
    a = np.roll(h, 1, 0) + 2 * h + np.roll(h, -1, 0); b = np.roll(h, 1, 1) + 2 * h + np.roll(h, -1, 1)
    return np.roll(a, -1, 1) - np.roll(a, 1, 1), np.roll(b, -1, 0) - np.roll(b, 1, 0)

# 16 x 16 sample points spread over the map: the same ones relief.inc reads from the live texture
def grid(w, h): return np.ix_((np.arange(16) * h) // 16 + h // 32, (np.arange(16) * w) // 16 + w // 32)

# Every height map in one DAT: (offset of the heights, w, h, 16-character name, heights). Hops from section header to section header.
def scan(p):
    out = []
    try: f = open(p, 'rb', buffering=0)
    except OSError: return p, out
    with f:
        n = os.fstat(f.fileno()).st_size; off = 0
        while off + 16 <= n:
            f.seek(off); b = f.read(48)
            if len(b) < 16: break
            v = struct.unpack_from('<I', b, 4)[0]; size = ((v >> 7) & 0x7FFFF) * 16
            if size < 16 or off + size > n: break
            if v & 0x7F == 0x5D and len(b) == 48:
                w, h = struct.unpack_from('<HH', b, 20)
                if 32 <= w <= 4096 and 32 <= h <= 4096 and 48 + w * h <= size: out.append((off + 48, w, h, b[32:48], f.read(w * h)))
            off += size
    return p, out

# "ROM\92\24.DAT" from a full path, so a game file and its overlay copy count as the same file
def rel(p):
    q = p.replace('/', '\\').upper(); i = q.rfind('\\ROM'); return q[i + 1:]

def main():
    out, roots = sys.argv[1], sys.argv[2:]; t0 = time.time(); base = {}; seen = {}; ents = []; paths = {}; pb = b''; nmaps = 0
    for k, r in enumerate(roots):
        L = sorted(os.path.join(d, f) for d, _, fs in os.walk(r) for f in fs if f.upper().endswith('.DAT') and '\\ROM' in ('\\' + os.path.relpath(d, r).upper()))
        with cf.ThreadPoolExecutor(8) as ex:
            for p, maps in ex.map(scan, L):
                for off, w, h, name, d in maps:
                    nmaps += 1; key = (w, h, d); a = np.frombuffer(d, np.uint8).reshape(h, w).astype(np.float32) / 255
                    su, sv = sobel(a); rms = float(np.sqrt((su * su + sv * sv).mean())); id_ = (rel(p), name)
                    # the first folder is the game: its size and slope let relief.inc keep the game's depth when an overlay map is larger
                    if k == 0: base[id_] = (w, h, rms)
                    bw, bh, br = base.get(id_, (w, h, rms))
                    if (key, bw, bh) in seen: continue
                    seen[(key, bw, bh)] = 1; l = 1 / np.sqrt(su * su + sv * sv + 1); g = grid(w, h)
                    # the signature: the normal's x and y at the sample points, as signed bytes
                    sig = np.clip(np.round(np.concatenate([(-su * l)[g].ravel(), (-sv * l)[g].ravel()]) * 381), -127, 127).astype(np.int8)
                    if p not in paths: paths[p] = len(pb); pb += os.path.abspath(p).encode('mbcs') + b'\0'
                    ents.append(struct.pack('<IIHHHHfI', paths[p], off, w, h, bw, bh, br, 0) + name + sig.tobytes())
        print(r, len(L), 'DATs,', nmaps, 'maps so far,', len(ents), 'distinct, %.0f s' % (time.time() - t0))
    with open(out + '.tmp', 'wb') as f: f.write(b'RLF1' + struct.pack('<II', len(ents), len(pb)) + b''.join(ents) + pb)
    os.replace(out + '.tmp', out); print('wrote', out, os.path.getsize(out))

if __name__ == '__main__': main()
