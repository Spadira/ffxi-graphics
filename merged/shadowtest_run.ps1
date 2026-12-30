# Builds shadowtest and runs it at several camera distances with the old depth-bias shadow lift
# (Lift = 0, Bias 50, Slope 20) and with the world-space lift. Usage: shadowtest_run.ps1 [-Backend dxvk] [-Lift 0.05]
param([string]$Backend = 'dxvk', [string]$Lift = '0.05')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vc = & (Join-Path $PSScriptRoot 'vcvars.ps1')
$cmd = "call `"$vc`" >nul 2>nul & cd /d `"$here`" & cl /nologo /EHsc /W1 /I..\d3d8to9\source shadowtest.cpp user32.lib & exit"
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"($cmd) > `"$here\st_build.txt`" 2>&1`"" -PassThru -NoNewWindow
$p.WaitForExit(120000) | Out-Null
$src = Get-Content (Join-Path $here '..\ffxichain\payload\ffxigraphics.ini')
$env:FFXICHAIN_NOBOX = '1'
# both modes reuse %TEMP%\fxshadow_<backend>; [Shadows] Bias / Slope / Lift are rewritten per mode
foreach ($mode in @(@{n = 'depth bias 50/20'; lift = '0'}, @{n = "lift $Lift"; lift = $Lift})) {
    $t = Join-Path $env:TEMP "fxshadow_$Backend"
    Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $t | Out-Null
    Copy-Item "$here\d3d8.dll", "$here\shadowtest.exe" $t
    $sec = ''
    $ini = foreach ($l in $src) {
        if ($l -match '^\[') { $sec = $l }
        if ($l -match '^Backend\s*=') { "Backend = $Backend" }
        elseif ($sec -eq '[Shadows]' -and $l -match '^Bias\s*=') { 'Bias = 50' }
        elseif ($sec -eq '[Shadows]' -and $l -match '^Slope\s*=') { 'Slope = 20' }
        elseif ($sec -eq '[Shadows]' -and $l -match '^Lift\s*=') { "Lift = $($mode.lift)" }
        else { $l }
    }
    if (-not ($src -match '^\[DXVK\]')) { $ini += '[DXVK]', 'dxvk.enableDescriptorHeap = False' }
    # The payload ini may have no [Chain] section: without it the loader picks dgVoodoo whatever -Backend says.
    if (-not ($ini -match '^Backend\s*=')) { $ini += '[Chain]', "Backend = $Backend" }
    Set-Content "$t\ffxigraphics.ini" $ini -Encoding ascii
    "== $($mode.n)"
    Push-Location $t
    foreach ($d in 10, 30, 80, 150) { & .\shadowtest.exe "$t\d3d8.dll" $d }
    Pop-Location
}
