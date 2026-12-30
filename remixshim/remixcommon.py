"""Bits the remixshim helper scripts all kept copying from each other.

Before this file existed, four scripts exec'd a slice of remixmatch.py's source to borrow its texture decoder, and
half a dozen had their own copy of the DAT section walk, the game / XIPivot paths and the ini rewrite. They all live
here now. Everything is plain functions with no side effects at import, so any script in this folder can pull it in
(the script's own folder is on sys.path when you run it, from any cwd, even with python -I).

numpy and xxhash are optional at import: cap_analyze.py or the ini writers run fine in a bare Python, and only the
functions that really need those packages complain when they're called without them.
"""
import collections
import csv
import os
import re
import struct

try:
    import numpy as np
except ImportError:  # only the decoder needs it; the log / ini scripts don't
    np = None
try:
    import xxhash
except ImportError:  # xi-tools' venv has no xxhash; only remix_hash() needs it
    xxhash = None

# The folder these scripts live in: their default inputs (rtx.conf, the texture csvs) sit right next to them.
HERE = os.path.dirname(os.path.abspath(__file__))

# Where the game and the XIPivot HD overlay live on this machine. The client loads the HD copy of a DAT when there is
# one, otherwise the game's own, and the two upload differently, so a lot of scripts look at both.
GAME_DIR = os.environ.get('FFXI_DIR', r'C:\Program Files (x86)\PlayOnline\SquareEnix\FINAL FANTASY XI')
HD_DIR = os.environ.get('FFXI_HD_DIR', r'C:\Windower4\addons\XIPivot\data\DATs\HD')


def chain_dir():
    # The chain's per-user folder (logs, dumps, normal maps, bisect state). A function rather than a constant so that
    # importing this module never trips over a missing LOCALAPPDATA in scripts that don't care about it.
    return os.path.join(os.environ['LOCALAPPDATA'], 'FFXIChain')


def zone_rel(z):
    # zones.json paths start with 'game/'; everything else wants the path relative to the game folder.
    return z['path'].replace('game/', '')


def split_tex_name(name):
    # A DAT texture name is 16 chars: an 8-char prefix (model, tim, effect, ...) and the 8-char texture name proper.
    return name[:8].strip(), name[8:].strip()


def alnum(s):
    # Strip anything that isn't a letter or digit; used to build ini key names from zone / mesh / texture names.
    return _NOT_ALNUM.sub('', s)


_NOT_ALNUM = re.compile(r'[^A-Za-z0-9]')


# --- DAT files -------------------------------------------------------------------------------------------------------

def dat_sections(b, clip=True):
    """Walk the sections of a DAT, yielding (index, type, offset, size) for each one.

    Every section starts with a 16-byte header whose second dword packs the type (low 7 bits) and the size in 16-byte
    units (next 19 bits). A size under 16 means we've run off the end into padding or garbage, so we stop.

    clip=True also stops at a section that claims to run past the end of the file. Some of the older scripts never
    had that check and happily handed on the truncated last section; they pass clip=False so they keep doing exactly
    what they always did.
    """
    off = 0; i = 0
    n = len(b)
    while off + 16 <= n:
        v = struct.unpack_from('<I', b, off + 4)[0]; size = ((v >> 7) & 0x7FFFF) * 16
        if size < 16 or (clip and off + size > n):
            return
        yield i, v & 0x7F, off, size
        off += size; i += 1


def rom_dats(root):
    # Every DAT under the game's ROM* folders, in a stable order (sorted ROM folders, then os.walk order inside them).
    dats = []
    for d in sorted(os.listdir(root)):
        if d.upper().startswith('ROM') and os.path.isdir(os.path.join(root, d)):
            for dp, _, fs in os.walk(os.path.join(root, d)):
                dats += [os.path.join(dp, f) for f in fs if f.upper().endswith('.DAT')]
    return dats


# --- texture decoder (moved here from remixmatch.py) -------------------------------------------------------------------
# These decode a 0x20 texture section to the 32-bit BGRA pixels FFXI ends up with, plus the raw bytes it actually
# uploads. They're the exact functions remixmatch.py used to define and the other scripts used to exec out of it.

def c565(c):
    # RGB565 -> 8-bit B, G, R (the way the DXT spec expands it: scale, don't just shift)
    r = ((c >> 11) & 31) * 255 // 31; g = ((c >> 5) & 63) * 255 // 63; b = (c & 31) * 255 // 31
    return np.stack([b, g, r], -1).astype(np.int32)


def dxt_decode(data, w, h, kind):
    # A plain software DXT1/3/5 decoder, all blocks at once with numpy. kind is the digit of the FourCC (1, 3 or 5).
    bw, bh = max(1, w // 4), max(1, h // 4)
    bs = 8 if kind == 1 else 16
    a = np.frombuffer(data[:bw * bh * bs], np.uint8).reshape(bh * bw, bs)
    col = a[:, bs - 8:]
    c0 = col[:, 0].astype(np.int32) | (col[:, 1].astype(np.int32) << 8)
    c1 = col[:, 2].astype(np.int32) | (col[:, 3].astype(np.int32) << 8)
    p0, p1 = c565(c0), c565(c1)
    # DXT1 with c0 <= c1 is the 3-colour + transparent-black mode; DXT3/5 colour blocks are always 4-colour
    four = (c0 > c1) | (kind != 1)
    p2 = np.where(four[:, None], (2 * p0 + p1) // 3, (p0 + p1) // 2)
    p3 = np.where(four[:, None], (p0 + 2 * p1) // 3, 0)
    pal = np.stack([p0, p1, p2, p3], 1)  # n,4,3
    bits = col[:, 4].astype(np.uint32) | (col[:, 5].astype(np.uint32) << 8) | (col[:, 6].astype(np.uint32) << 16) | (col[:, 7].astype(np.uint32) << 24)
    idx = np.stack([(bits >> (2 * i)) & 3 for i in range(16)], 1)  # n,16
    rgb = np.take_along_axis(pal, idx[:, :, None].astype(np.int64).repeat(3, 2), 1)  # n,16,3
    if kind == 1:
        alpha = np.where((~four[:, None]) & (idx == 3), 0, 255)
    elif kind == 3:
        # DXT3: 16 explicit 4-bit alphas, scaled to 0..255
        ab = a[:, :8].astype(np.uint64)
        aw = np.zeros(len(a), np.uint64)
        for i in range(8): aw |= ab[:, i] << np.uint64(8 * i)
        alpha = np.stack([((aw >> np.uint64(4 * i)) & np.uint64(15)).astype(np.int32) * 17 for i in range(16)], 1)
    else:
        # DXT5: two endpoints and 3-bit indices into an 8- or 6-step ramp
        a0 = a[:, 0].astype(np.int32); a1 = a[:, 1].astype(np.int32)
        ab = a[:, 2:8].astype(np.uint64); aw = np.zeros(len(a), np.uint64)
        for i in range(6): aw |= ab[:, i] << np.uint64(8 * i)
        ai = np.stack([((aw >> np.uint64(3 * i)) & np.uint64(7)).astype(np.int32) for i in range(16)], 1)
        tab = np.stack([a0, a1] + [np.where(a0 > a1, ((7 - k) * a0 + k * a1) // 7, ((5 - k) * a0 + k * a1) // 5) for k in range(1, 5)]
                       + [np.where(a0 > a1, (2 * a0 + 5 * a1) // 7, 0), np.where(a0 > a1, (a0 + 6 * a1) // 7, 255)], 1)
        alpha = np.take_along_axis(tab, ai.astype(np.int64), 1)
    px = np.concatenate([rgb, alpha[:, :, None]], 2).astype(np.uint8)  # n,16,4 (B,G,R,A)
    img = px.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, 4)
    return img[:h, :w]


def images(sec):
    """Every candidate image of one texture section, by variant name.

    DXT sections give 'dxt' (decoded pixels), 'raw' (the blocks as stored, which is what FFXI uploads),
    'rawfullflip' (the blocks flipped bottom-up, block contents included) and 'dxt_a128' (alpha squashed to FFXI's
    PS2-style 128 = 1.0). Palette sections give 'pal' (palette expanded, rows as stored). A section we can't make
    sense of gives an empty dict.
    """
    flag = sec[0]
    w, h = struct.unpack_from('<ii', sec, 21); h = abs(h)
    out = {}
    four = sec[57:61]
    if four in (b'1TXD', b'3TXD', b'5TXD'):
        n = struct.unpack_from('<I', sec, 61)[0]
        kind = int(chr(four[0]))
        try:
            img = dxt_decode(sec[69:69 + n], w, h, kind)
        except Exception:
            return out
        out['dxt'] = img
        bs = 8 if kind == 1 else 16; bw, bh = max(1, w // 4), max(1, h // 4)
        raw = np.frombuffer(sec[69:69 + bw * bh * bs], np.uint8).reshape(bh, bw, bs)
        out['raw'] = raw
        f = raw[::-1].copy()
        f[..., bs - 4:] = f[..., bs - 4:][..., ::-1]          # colour index rows (1 byte each)
        if kind == 3: f[..., :8] = f[..., :8].reshape(bh, bw, 4, 2)[..., ::-1, :].reshape(bh, bw, 8)
        out['rawfullflip'] = f
        a = img.copy(); a[..., 3] = (a[..., 3].astype(np.int32) * 128 // 255).astype(np.uint8); out['dxt_a128'] = a
    elif w > 0 and h > 0 and len(sec) >= 57 + 1024 + w * h:
        # flag 0xB1 sections carry 4 more header bytes before the palette, like the DXT ones (checked against the chain's
        # dump of Zeruhn Mines' 'effect ligh' halo: palette at 61, indices at 1085, rows bottom-up)
        po = 61 if flag == 0xB1 else 57
        pal = np.frombuffer(sec[po:po + 1024], np.uint8).reshape(256, 4)
        idx = np.frombuffer(sec[po + 1024:po + 1024 + w * h], np.uint8)
        out['pal'] = pal[idx].reshape(h, w, 4)
    return out


def upload_image(sec, im):
    """Pick the variant FFXI really uploads out of images(sec): (variant, upload_array, pixels, format) or None.

    These are the variants the shim's logged in-game hashes matched: DXT textures go up as their raw blocks, palette
    textures as the expanded rows flipped bottom-up.
    """
    if 'raw' in im:
        return 'raw', im['raw'], im['dxt'], 'DXT' + chr(sec[57])
    if 'pal' in im:
        return 'pal_flip', im['pal'][::-1], im['pal'], 'PAL'
    return None


def upload_bytes(arr):
    # The bytes both hashes are taken over: the upload array laid out contiguously.
    return np.ascontiguousarray(arr).tobytes()


def remix_hash(data):
    # RTX Remix's texture hash (XXH3-64), formatted the way rtx.conf and the csvs write it.
    return '0x%016X' % xxhash.xxh3_64_intdigest(data)


def alpha_class(img):
    """How a texture uses alpha: (class, alpha values, distinct levels, amin, amax).

    opaque = all 255, half_opaque = all 128 (FFXI's PS2-style "1.0"), flat_N = one other constant, cutout = exactly
    two levels, soft = a real gradient.
    """
    a = img[..., 3].ravel(); u = np.unique(a); amin, amax = int(a.min()), int(a.max())
    if amin == amax:
        cls = 'opaque' if amin == 255 else 'half_opaque' if amin == 128 else 'flat_%d' % amin
    elif len(u) == 2:
        cls = 'cutout'
    else:
        cls = 'soft'
    return cls, a, u, amin, amax


# --- csv inputs ----------------------------------------------------------------------------------------------------------

def inventory_names(path=None):
    # remix hash -> {'prefix:name', ...} from remix_texture_hashes.csv, so frame captures can say what a hash is.
    names = collections.defaultdict(set)
    for r in csv.DictReader(open(path or os.path.join(HERE, 'remix_texture_hashes.csv'))):
        names[r['remix_hash']].add(r['name'][:8].strip() + ':' + r['name'][8:].strip())
    return names


def solid_alpha_votes(path, skip_blank=False):
    # remix hash -> {is_solid, ...} from an alpha csv. FFXI stores alpha PS2-style (DXT3 tops out at 136 = 8/15,
    # palette at 128), so a texture whose alpha never drops below 119 (7/15) and never reaches 255 is really solid.
    # A hash shared by several textures collects one vote from each; callers only trust {True}.
    solid = collections.defaultdict(set)
    for r in csv.DictReader(open(path, encoding='utf-8', errors='replace')):
        if skip_blank and not r['remix_hash']:
            continue
        solid[r['remix_hash']].add(int(r['amin']) >= 119 and int(r['amax']) < 255)
    return solid


# --- ini files -----------------------------------------------------------------------------------------------------------

def read_ini(path):
    # The ini as-is (newline='' keeps \r\n intact) plus the line ending it uses, so we write it back the same way.
    t = open(path, encoding='utf-8', errors='replace', newline='').read()
    return t, ('\r\n' if '\r\n' in t else '\n')


def backup_once(path, text, suffix):
    # Keep the very first version we touched (<ini><suffix>); later runs never overwrite it.
    if not os.path.exists(path + suffix):
        open(path + suffix, 'w', encoding='utf-8', newline='').write(text)


def replace_ini_section(path, section, lines, backup_suffix):
    # Drop [section] wherever it is and append the new lines at the end of the file, after a one-time backup.
    t, nl = read_ini(path)
    backup_once(path, t, backup_suffix)
    t = re.sub(r'(?ms)^\[' + re.escape(section) + r'\].*?(?=^\[|\Z)', '', t).rstrip() + nl + nl
    open(path, 'w', encoding='utf-8', newline='').write(t + nl.join(lines) + nl)
