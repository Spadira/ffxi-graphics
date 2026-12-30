# Builds fftest, runs each scene with [Lights] PerPixel = 0 and 1 on a backend, and compares the images.
# Usage: fftest_run.ps1 [-Backend dgvoodoo|dxvk]
# Uses merged\d3d8.dll as built (build.ps1 first). Each run gets its own %TEMP%\fxff_<backend>_<PerPixel> folder
# with the payload ini, so nothing outside TEMP is touched; fftest_diff.py prints the per-scene differences.
param([string]$Backend = 'dgvoodoo')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vc = & (Join-Path $PSScriptRoot 'vcvars.ps1')
$cmd = "call `"$vc`" >nul 2>nul & cd /d `"$here`" & cl /nologo /EHsc /W1 /I..\d3d8to9\source fftest.cpp user32.lib & exit"
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"($cmd) > `"$here\ft_build.txt`" 2>&1`"" -PassThru -NoNewWindow
$p.WaitForExit(120000) | Out-Null  # build errors land in ft_build.txt; a failed build reruns the old fftest.exe
$src = Get-Content (Join-Path $here '..\ffxichain\payload\ffxigraphics.ini')
$env:FFXICHAIN_NOBOX = '1'
foreach ($pp in 0, 1) {
    $t = Join-Path $env:TEMP "fxff_${Backend}_$pp"
    Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $t | Out-Null
    Copy-Item "$here\d3d8.dll", "$here\fftest.exe" $t
    # [Lights] PerPixel = this run's value; softening, highlight roll-off, lamp limits, bloom and SMAA off, so only per-pixel lighting differs
    $in = $false
    $ini = foreach ($l in $src) {
        if ($l -match '^\[') { $in = $l -eq '[Lights]' }
        if ($l -match '^Backend\s*=') { "Backend = $Backend" }
        elseif ($in -and $l -match '^PerPixel\s*=') { "PerPixel = $pp" }
        elseif ($in -and $l -match '^Enabled\s*=') { 'Enabled = 0' }
        elseif ($in -and $l -match '^(Highlights|RangeFade|MinDistance|LampLimit|Memory)\s*=') { "$($Matches[1]) = 0" }
        elseif ($l -match '^(LampBoost|Exposure|Bloom|AA)\s*=') { "$($Matches[1]) = $(if ($Matches[1] -eq 'LampBoost') { 1 } else { 0 })" }
        else { $l }
    }
    if (-not ($src -match '^\[DXVK\]')) { $ini += '[DXVK]', 'dxvk.enableDescriptorHeap = False' }
    # The payload ini may have no [Chain] section: without it the loader picks dgVoodoo whatever -Backend says.
    if (-not ($ini -match '^Backend\s*=')) { $ini += '[Chain]', "Backend = $Backend" }
    Set-Content "$t\ffxigraphics.ini" $ini -Encoding ascii
    Push-Location $t
    foreach ($s in 1..9) { & .\fftest.exe "$t\d3d8.dll" $s | Out-Null }
    Pop-Location
}
python -I (Join-Path $here 'fftest_diff.py') (Join-Path $env:TEMP "fxff_${Backend}_0") (Join-Path $env:TEMP "fxff_${Backend}_1")
