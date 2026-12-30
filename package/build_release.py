"""Builds everything and packs the zip for players: package/dist/FFXI-Graphics-<date>-<build id>.zip
Usage: python package/build_release.py   (python tools/get_dxvk.py once before)
Reads and writes only inside this repository, never the game folders. The zip holds plain batch files: the player's
PC needs no PowerShell and no Python."""
import datetime, os, shutil, subprocess, sys, zipfile

PKG = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(PKG)
SHARE = os.path.join(ROOT, 'merged', 'share')
CSC = os.path.join(os.environ.get('WINDIR', r'C:\Windows'), r'Microsoft.NET\Framework64\v4.0.30319\csc.exe')


def run(what, cmd, cwd):
    print('building', what)
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if r.returncode:
        sys.exit('%s failed:\n%s\n%s' % (what, r.stdout[-3000:], r.stderr[-3000:]))


def text(path):
    """A text file with Windows line endings: batch files with others can misbehave."""
    with open(path, 'rb') as f:
        return f.read().replace(b'\r\n', b'\n').replace(b'\n', b'\r\n')


def main():
    for f in ('dxvk_d3d8.dll', 'dxvk_d3d9.dll'):
        if not os.path.exists(os.path.join(ROOT, 'ffxichain', 'payload', f)):
            sys.exit('%s is missing: run  python tools/get_dxvk.py  first' % f)
    run('d3d8.dll (a minute or two)', ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', os.path.join(ROOT, 'merged', 'build.ps1'), '-Share'], ROOT)
    run('FFXIGraphics.exe', [CSC, '/nologo', '/target:winexe', '/out:FFXIGraphics.exe', 'FFXIGraphics.cs'], os.path.join(ROOT, 'gui'))

    build = open(os.path.join(SHARE, 'build_id.txt')).read().strip()
    date = datetime.date.today().isoformat()
    name = 'FFXI-Graphics-%s-%s' % (date, build)
    read = lambda *p: open(os.path.join(ROOT, *p), 'rb').read()
    dll = read('merged', 'share', 'd3d8.dll')
    if build.encode() not in dll:
        sys.exit('d3d8.dll does not carry build id %s: an old file?' % build)
    exe = read('gui', 'FFXIGraphics.exe')
    for f, b in (('d3d8.dll', dll), ('FFXIGraphics.exe', exe)):     # nothing about this PC goes to the players
        low = b.replace(b'\0', b'').lower()                       # also finds UTF-16 text
        for private in (ROOT, os.path.expanduser('~')):
            if private.lower().encode() in low:
                sys.exit('%s contains the path %s' % (f, private))
    files = {
        'install.bat': text(os.path.join(PKG, 'install.bat')),
        'uninstall.bat': text(os.path.join(PKG, 'uninstall.bat')),
        'README.txt': text(os.path.join(PKG, 'README.txt')),
        'THIRD-PARTY-NOTICES.txt': text(os.path.join(PKG, 'THIRD-PARTY-NOTICES.txt')),
        'LICENSE.txt': text(os.path.join(ROOT, 'LICENSE')),
        'setup/ffxigfx.cmd': text(os.path.join(PKG, 'setup', 'ffxigfx.cmd')),
        'files/d3d8.dll': dll,
        'files/FFXIGraphics.exe': exe,
        'files/ffxigraphics.ini': read('merged', 'share', 'ffxigraphics.ini'),
        'files/ffxi_zonelights.txt': read('package', 'data', 'ffxi_zonelights.txt'),
        'files/VERSION.txt': ('%s build %s\r\n' % (date, build)).encode(),
    }
    stage = os.path.join(PKG, 'dist', name)
    if os.path.isdir(stage):
        shutil.rmtree(stage)
    for rel, data in files.items():
        p = os.path.join(stage, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as f:
            f.write(data)
    with zipfile.ZipFile(stage + '.zip', 'w', zipfile.ZIP_DEFLATED) as z:
        for rel, data in files.items():
            z.writestr(name + '/' + rel, data)
    print('done:', stage + '.zip', '%.1f MB' % (os.path.getsize(stage + '.zip') / 1e6))


if __name__ == '__main__':
    main()
