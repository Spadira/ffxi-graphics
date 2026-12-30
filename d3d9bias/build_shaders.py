"""How every *_ps.h / *_vs.h / *_cs.h / smaa*_q*.h header here is made: the fxc command per header (profile,
entry point, variable name, defines; the frame generation shaders use /O3, the rest fxc's defaults).
Recompiles them all into <outdir> and compares the bytecode with the checked-in headers.
Usage: python -I build_shaders.py <d3d9bias dir> <outdir> [--install]
--install copies the regenerated headers over the originals when (and only when) the bytecode is identical."""
import glob, os, re, subprocess, sys, shutil

FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.19041.0\x64\fxc.exe'
if not os.path.exists(FXC):  # another Windows SDK: its newest fxc (the bytecode may then differ a little)
    FXC = max(glob.glob(r'C:\Program Files (x86)\Windows Kits\10\bin\*\x64\fxc.exe'), default='fxc.exe')
J = [  # header, source, entry, profile, defines
    ('ao_vs', 'ao.hlsl', 'vs_main', 'vs_3_0', []), ('ao_ps', 'ao.hlsl', 'ps_ao', 'ps_3_0', []),
    ('aoblur_ps', 'ao.hlsl', 'ps_blur', 'ps_3_0', []), ('sshadow_ps', 'ao.hlsl', 'ps_shadow', 'ps_3_0', []),
    ('blur_ps', 'blur.hlsl', 'main', 'ps_2_0', [], 'g_blurPS'), ('bump_ps', 'bump.hlsl', 'main', 'ps_2_0', []),
    ('bumppp_vs', 'bumppp.hlsl', 'vsmain', 'vs_3_0', []), ('bumppp_ps', 'bumppp.hlsl', 'psmain', 'ps_3_0', []),
    ('relief_vs', 'relief.hlsl', 'vsmain', 'vs_3_0', []), ('relief_ps', 'relief.hlsl', 'psmain', 'ps_3_0', []),
    ('depthview_ps', 'depthview.hlsl', 'main', 'ps_2_0', []),
    ('fg_prep_cs', 'fg.hlsl', 'cs_prep', 'cs_5_0', []), ('fg_block_cs', 'fg.hlsl', 'cs_block', 'cs_5_0', []),
    ('fg_pixel_cs', 'fg.hlsl', 'cs_pixel', 'cs_5_0', []), ('fg_splat_cs', 'fg.hlsl', 'cs_splat', 'cs_5_0', []),
    ('fg_full_vs', 'fg.hlsl', 'vs_full', 'vs_5_0', []), ('fg_interp_ps', 'fg.hlsl', 'ps_interp', 'ps_5_0', []),
    ('fgdepth_ps', 'fgdepth.hlsl', 'ps_depth', 'ps_3_0', []),
    ('fgmv_vs', 'fgmv.hlsl', 'vs_mv', 'vs_3_0', []), ('fgmv_ps', 'fgmv.hlsl', 'ps_mv', 'ps_3_0', []),
    ('glowtrail_ps', 'glowtrail.hlsl', 'ps_trail', 'ps_3_0', []),
    ('post_prefilter_ps', 'post.hlsl', 'ps_prefilter', 'ps_3_0', []), ('post_down_ps', 'post.hlsl', 'ps_down', 'ps_3_0', []),
    ('post_up_ps', 'post.hlsl', 'ps_up', 'ps_3_0', []), ('post_final_ps', 'post.hlsl', 'ps_final', 'ps_3_0', []),
    ('taa_ps', 'taa.hlsl', 'ps_main', 'ps_3_0', []),
    ('smaa3_vs', 'smaa_ffxi.hlsl', 'vs_main', 'vs_3_0', ['PASS=3']), ('smaa3_ps', 'smaa_ffxi.hlsl', 'ps_main', 'ps_3_0', ['PASS=3']),
]
PRESETS = ['SMAA_PRESET_LOW', 'SMAA_PRESET_MEDIUM', 'SMAA_PRESET_HIGH', 'SMAA_PRESET_ULTRA']
for q in range(4):
    for p in (1, 2):
        for k, prof in (('vs', 'vs_3_0'), ('ps', 'ps_3_0')):
            J.append((f'smaa{p}_{k}_q{q}', 'smaa_ffxi.hlsl', f'{k}_main', prof, [f'PASS={p}', 'SMAA_Q', PRESETS[q]]))

def bytecode(path):
    t = open(path, encoding='latin-1').read()
    m = re.search(r'\[\]\s*=\s*\{(.*?)\};', t, re.S)
    return bytes(int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\d+', m.group(1)))

def main():
    src, out = sys.argv[1], sys.argv[2]
    install = '--install' in sys.argv
    os.makedirs(out, exist_ok=True)
    bad = 0
    for j in J:
        hdr, hl, ent, prof, defs = j[:5]
        var = j[5] if len(j) > 5 else 'g_' + hdr
        o = os.path.join(out, hdr + '.h')
        flags = ['/O3'] if hdr.startswith('fg') else []
        cmd = [FXC, '/nologo'] + flags + ['/T', prof, '/E', ent, '/Vn', var, '/Fh', o] + sum([['/D', d] for d in defs], []) + [hl]
        r = subprocess.run(cmd, cwd=src, capture_output=True, text=True)
        orig = os.path.join(src, hdr + '.h')
        if r.returncode:
            print(f'{hdr}: fxc FAILED {r.stdout} {r.stderr}'); bad += 1; continue
        same_code = bytecode(o) == bytecode(orig)
        same_file = open(o, 'rb').read() == open(orig, 'rb').read()
        print(f'{hdr:20s} bytecode {"same" if same_code else "DIFFERENT"}  file {"same" if same_file else "differs"}')
        if not same_code: bad += 1
        elif install and not same_file: shutil.copy(o, orig)
    print('mismatches:', bad)
    return 1 if bad else 0

if __name__ == '__main__':
    sys.exit(main())
