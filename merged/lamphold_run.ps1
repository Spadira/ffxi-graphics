# Lamp hold test: fftest scene 2 with per-pixel lighting, the lamp left out on the last frame. With [Lights] Hold the
# last frame should match the lamp-on image; with Hold = 0 it should not. Runs merged\d3d8.dll as built in
# %TEMP%\fxhold_<case>, on DXVK unless the payload ini names a backend.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vc = & (Join-Path $PSScriptRoot 'vcvars.ps1')
$cmd = "call `"$vc`" >nul 2>nul & cd /d `"$here`" & cl /nologo /EHsc /W1 /I..\d3d8to9\source fftest.cpp user32.lib & exit"
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"($cmd) > `"$here\ft_build.txt`" 2>&1`"" -PassThru -NoNewWindow
$p.WaitForExit(120000) | Out-Null
$src = Get-Content (Join-Path $here '..\ffxichain\payload\ffxigraphics.ini')
$env:FFXICHAIN_NOBOX = '1'; $env:FFTEST_FRAMES = '6'
$out = @{}
# on: the lamp stays (reference); hold / nohold: the lamp is left out of the last frame, with Hold 1500 or 0
foreach ($case in @(@{n='on'; hold=1500; off=$false}, @{n='hold'; hold=1500; off=$true}, @{n='nohold'; hold=0; off=$true})) {
    $t = Join-Path $env:TEMP "fxhold_$($case.n)"
    Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $t | Out-Null
    Copy-Item "$here\d3d8.dll", "$here\fftest.exe" $t
    $in = $false
    $ini = foreach ($l in $src) {
        if ($l -match '^\[') { $in = $l -eq '[Lights]' }
        if ($in -and $l -match '^PerPixel\s*=') { 'PerPixel = 1' } elseif ($in -and $l -match '^Enabled\s*=') { 'Enabled = 0' } else { $l }
        if ($l -eq '[Lights]') { "Hold = $($case.hold)" }  # Hold goes right under the section header
    }
    if (-not ($ini -match '^Backend\s*=')) { $ini += '[Chain]', 'Backend = dxvk' }
    Set-Content "$t\ffxigraphics.ini" $ini -Encoding ascii
    if ($case.off) { $env:FFTEST_LAMPOFF_LAST = '1' } else { Remove-Item env:FFTEST_LAMPOFF_LAST -ErrorAction SilentlyContinue }
    Push-Location $t; & .\fftest.exe "$t\d3d8.dll" 2 | Out-Null; Pop-Location
    $out[$case.n] = "$t\fftest_2.raw"
}
Remove-Item env:FFTEST_LAMPOFF_LAST, env:FFTEST_FRAMES -ErrorAction SilentlyContinue
# mean blue-byte difference over every 7th pixel; the hold run should be near 0 and the nohold run clearly not
python -I -c "
import sys
a=open(sys.argv[1],'rb').read(); b=open(sys.argv[2],'rb').read(); c=open(sys.argv[3],'rb').read()
d=lambda x,y: sum(abs(x[i]-y[i]) for i in range(0,len(x),4*7))/ (len(x)/(4*7))
print('lamp left out, hold on : mean diff to lamp-on image %.3f' % d(a,b))
print('lamp left out, hold off: mean diff to lamp-on image %.3f' % d(a,c))
" $out['on'] $out['hold'] $out['nohold']
