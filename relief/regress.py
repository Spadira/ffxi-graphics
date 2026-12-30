"""The installed DLL and the new one with [Bump] Relief off must draw the same bytes: fftest 1-9, bumptest variants, sbtest.
Usage: regress.py <old dll> <new dll>"""
import os, re, sys, subprocess, shutil, hashlib, tempfile, filecmp
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'); M = os.path.join(ROOT, 'merged'); T = os.path.join(tempfile.gettempdir(), 'fxregress'); src = open(os.path.join(ROOT, 'ffxichain', 'payload', 'ffxigraphics.ini'), encoding='latin1').read().split('\n')
# bumptest variants, by environment variable
V = {'plain': {}, 'mix': {'BUMPTEST_MIX': '1'}, 'tilt': {'BUMPTEST_TILT': '1'}, 'bright': {'BUMPTEST_BRIGHT': '1'}}
from keep_log import keep; keep()
R = {}
# each DLL at two bump strengths, each in a folder of its own with the default settings and Relief off
for tag, dll in (('old', sys.argv[1]), ('new', sys.argv[2])):
    for st in ('1', '0.4'):
        d = os.path.join(T, tag + '_' + st); shutil.rmtree(d, ignore_errors=True); os.makedirs(d); shutil.copy(dll, d + r'\d3d8.dll')
        for e in ('fftest.exe', 'bumptest.exe', 'sbtest.exe'):
            if os.path.exists(M + '\\' + e): shutil.copy(M + '\\' + e, d)
        sec = ''; ini = []
        for l in src: sec = l.strip() if l.startswith('[') else sec; ini.append('Strength = ' + st if sec == '[Bump]' and re.match(r'Strength\s*=', l) else l)
        ini = [l for l in ini if not l.startswith(('Backend', 'Relief', 'Extend'))]; k = [i for i, l in enumerate(ini) if l.strip() == '[Chain]']
        if k: ini.insert(k[0] + 1, 'Backend = dxvk')
        else: ini += ['[Chain]', 'Backend = dxvk']
        if '[DXVK]' not in '\n'.join(ini): ini += ['[DXVK]', 'dxvk.enableDescriptorHeap = False']
        open(d + r'\ffxigraphics.ini', 'w', encoding='latin1').write('\n'.join(ini))
        env = dict(os.environ, FFXICHAIN_NOBOX='1'); P = []
        jobs = [('bt_' + n, [d + r'\bumptest.exe', d + r'\d3d8.dll'], e) for n, e in V.items()] + ([('sb', [d + r'\sbtest.exe', d + r'\d3d8.dll', '90', '600', 'w'], {})] if os.path.exists(d + r'\sbtest.exe') else [])
        if st == '1': jobs += [('ff%d' % s, [d + r'\fftest.exe', d + r'\d3d8.dll', str(s)], {}) for s in range(1, 10)]
        # at most four at a time; one that hangs counts as different
        while jobs or P:
            while jobs and len(P) < 4: n, c, e = jobs.pop(0); P.append((n, subprocess.Popen(c, cwd=d, env=dict(env, **e), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)))
            n, p = P.pop(0)
            try: R[(tag, st, n)] = p.communicate(timeout=40)[0].replace(dll.encode(), b'')
            except subprocess.TimeoutExpired: p.kill(); R[(tag, st, n)] = b'TIMEOUT'
# first the printed results, then every picture byte for byte
bad = 0; same = 0; pics = 0
for (t, st, n), o in R.items():
    if t == 'new':
        a = R[('old', st, n)]; ok = (a == o or (n == 'sb' and len(o) == len(a))) and len(o) > 5 and b'TIMEOUT' not in o; same += ok; bad += not ok
        if not ok: print(st, n, 'DIFFERENT OUTPUT', a[-160:], o[-160:])
for st in ('1', '0.4'):
    a, b = (os.path.join(T, t + '_' + st) for t in ('old', 'new'))
    for f in sorted(os.listdir(b)):
        if f.endswith(('.dll', '.exe', '.ini', '.log', '.dxvk-cache')): continue
        ok = os.path.exists(a + '\\' + f) and filecmp.cmp(a + '\\' + f, b + '\\' + f, False); pics += ok; bad += not ok
        if not ok: print(st, f, 'differs')
print(same, 'text results and', pics, 'pictures identical;', bad, 'different')
