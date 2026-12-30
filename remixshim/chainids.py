# chainids.py -- the DXVK chain's texture id (d3d9bias hashTexture: FNV-1a over width, height, D3DFORMAT and level 0's
# rows) for every texture section of a DAT, computed offline the way FFXI uploads it (the shared decoder in
# remixcommon.py: DXT -> raw blocks, palette -> A8R8G8B8 rows bottom-up, the same bytes the Remix hash is taken over).
# Library: tex_ids(dat_bytes) -> [(section_index, name, w, h, fmt, chain_id_hex, remix_hash_hex)]. CLI: chainids.py <DAT>...
#
# Other scripts import this (flag_rules, normalmaps, sprite_halos, zfight, zfight_rules), so keep tex_ids, fnv,
# D3DFMT and _ns where they are.
import os, struct, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # so remixcommon.py is found even under python -I
import remixcommon
from remixcommon import dat_sections, upload_image, upload_bytes
try:
    import xxhash
except ImportError:  # xi-tools' venv has no xxhash: chain ids only
    xxhash = None

here = os.path.dirname(os.path.abspath(__file__))
# The decoder used to be exec'd out of remixmatch.py into this namespace; normalmaps.py and sprite_halos.py (and
# maybe older scripts elsewhere) still reach for _ns['images'], so the dict stays as a thin alias.
_ns = {'np': np, 'struct': struct, 'c565': remixcommon.c565, 'dxt_decode': remixcommon.dxt_decode, 'images': remixcommon.images}
D3DFMT = {'DXT1': 0x31545844, 'DXT2': 0x32545844, 'DXT3': 0x33545844, 'DXT4': 0x34545844, 'DXT5': 0x35545844, 'PAL': 21}


def fnv(data, h=2166136261):
    # FNV-1a, vectorised in chunks would change nothing: keep the plain loop on a bytes object (fast enough per zone)
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def chain_id(data, w, h, fmt):
    # The chain's id for one upload: FNV-1a seeded with the (w, h, D3DFORMAT) header, then over the level-0 bytes.
    return '%08x' % fnv(data, fnv(struct.pack('<III', w, h, D3DFMT[fmt])))


def tex_ids(b):
    # One row per texture section the chain could see: index, name, size, format, chain id and (if xxhash is around)
    # the Remix hash of the same upload.
    out = []
    for i, t, off, size in dat_sections(b):
        if t != 0x20: continue
        sec = b[off + 16:off + size]; name = sec[1:17].decode('latin-1', 'replace').strip()
        try: im = remixcommon.images(sec)
        except Exception: im = {}
        up = upload_image(sec, im)
        if up is not None and up[3] in D3DFMT:
            _, arr, img, fmt = up
            data = upload_bytes(arr); h_, w_ = img.shape[0], img.shape[1]
            out.append((i, name, w_, h_, fmt, chain_id(data, w_, h_, fmt), ('0x%016X' % xxhash.xxh3_64_intdigest(data)) if xxhash else ''))
    return out


if __name__ == '__main__':
    for p in sys.argv[1:]:
        for r in tex_ids(open(p, 'rb').read()): print(p, *r)
