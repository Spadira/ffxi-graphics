# Runs fftest with an FFXI-style glow pass (on 6 / off 6 frames, two small-glow frames 15-16), a second effect that
# reads another large target every frame, and one washed-out frame (25), through the chain; GameGlow / GlowTrail as
# given. Shows nothing itself: read the build cache log ("glow jump", "screen blink", "glow log").
# Usage: glowlog_run.ps1 [-Gain 1.5] [-Trail 0.5]   (merged\d3d8.dll as built, in %TEMP%\fxglowlog; DXVK unless
# the payload ini names a backend)
param([double]$Gain = 1.5, [double]$Trail = 0.5)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vc = & (Join-Path $PSScriptRoot 'vcvars.ps1')
$cmd = "call `"$vc`" >nul 2>nul & cd /d `"$here`" & cl /nologo /EHsc /W1 /I..\d3d8to9\source fftest.cpp user32.lib & exit"
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"($cmd) > `"$here\ft_build.txt`" 2>&1`"" -PassThru -NoNewWindow
$p.WaitForExit(120000) | Out-Null
$t = Join-Path $env:TEMP 'fxglowlog'
Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $t | Out-Null
Copy-Item "$here\d3d8.dll", "$here\fftest.exe" $t
$ini = Get-Content (Join-Path $here '..\ffxichain\payload\ffxigraphics.ini')
if (-not ($ini -match '^Backend\s*=')) { $ini += '[Chain]', 'Backend = dxvk' }
# the payload has no [Post] section (a second one would be ignored, so only add it when missing)
if (-not ($ini -match '^\[Post\]')) { $ini += '[Post]', 'GlowFilter=1', "GameGlow=$Gain", "GlowTrail=$Trail" }
Set-Content "$t\ffxigraphics.ini" $ini -Encoding ascii
$env:FFXICHAIN_NOBOX = '1'; $env:FFTEST_OFFSCREEN = '1'; $env:FFTEST_GLOW = '1'; $env:FFTEST_BLINK = '1'; $env:FFTEST_GLOW2 = '1'
$env:FFTEST_W = '1024'; $env:FFTEST_H = '1024'; $env:FFTEST_FRAMES = '30'
Push-Location $t
& .\fftest.exe "$t\d3d8.dll" 1
Pop-Location
# leave the shell as it was, so a later fftest run doesn't inherit these
foreach ($v in 'FFTEST_OFFSCREEN', 'FFTEST_GLOW', 'FFTEST_BLINK', 'FFTEST_GLOW2', 'FFTEST_W', 'FFTEST_H', 'FFTEST_FRAMES') { Remove-Item "env:$v" }
