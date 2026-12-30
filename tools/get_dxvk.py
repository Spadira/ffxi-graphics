"""Downloads the official DXVK release and puts its two 32-bit DLLs where the build expects them (ffxichain/payload).
Usage: python tools/get_dxvk.py [<dxvk-3.1.1.tar.gz already downloaded>]
The archive and both DLLs must match the hashes below, so what gets built in is what was tested. For another DXVK
version change VERSION and all three hashes, then run the tests."""
import hashlib, io, os, sys, tarfile, urllib.request

VERSION = '3.1.1'
URL = 'https://github.com/doitsujin/dxvk/releases/download/v%s/dxvk-%s.tar.gz' % (VERSION, VERSION)
ARCHIVE = '40565b4a724aadc4433fa4e010b4b23916d9b1f1baeee64e17186db94f54e608'
FILES = {  # name in the archive: (name in payload, sha256)
    'x32/d3d8.dll': ('dxvk_d3d8.dll', '9152ba43386e756790a66f61cdcee01b3287d156d4161c7456d816faa82fc364'),
    'x32/d3d9.dll': ('dxvk_d3d9.dll', '265888c31ca78dffa290c39cb7e50bfb02762590e41927906e46fb32f01497fa'),
}
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'ffxichain', 'payload')


def check(what, data, want):
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        sys.exit('%s is not the tested file (sha256 %s). Nothing was written.' % (what, got))


def main():
    if len(sys.argv) > 1:
        data = open(sys.argv[1], 'rb').read()
    else:
        print('downloading', URL)
        data = urllib.request.urlopen(URL, timeout=60).read()
    check('the archive', data, ARCHIVE)
    found = {}
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for name, (_, want) in FILES.items():  # read by name only: nothing else is unpacked
            found[name] = t.extractfile('dxvk-%s/%s' % (VERSION, name)).read()
            check(name, found[name], want)
    os.makedirs(OUT, exist_ok=True)
    for name, (local, _) in FILES.items():
        with open(os.path.join(OUT, local), 'wb') as f:
            f.write(found[name])
        print('ok', local)


if __name__ == '__main__':
    main()
