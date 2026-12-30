# Builds relieftest and runs it with [Bump] Relief 0 and 1 in its own TEMP folders. Usage: run_relieftest.ps1 [-Backend dxvk]
param([string]$Backend = 'dxvk', [string]$Dumps, [string]$Relief = $PSScriptRoot, [string]$MapA, [string]$Tag = '', [string]$MapZ, [string]$Extend = '1', [string]$Strength = '1', [switch]$NoBuild)
$ErrorActionPreference = 'Stop'
python "$PSScriptRoot\keep_log.py"  # a real play log is set aside first
$here = Join-Path $PSScriptRoot '..\merged'
$vc = & (Join-Path $here 'vcvars.ps1')
if (-not $NoBuild) {
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"call `"$vc`" >nul 2>nul & cd /d `"$here`" & cl /nologo /EHsc /W1 /I..\d3d8to9\source relieftest.cpp user32.lib > `"$PSScriptRoot\rt_build.txt`" 2>&1`"" -PassThru -NoNewWindow
$p.WaitForExit(120000) | Out-Null
Get-Content "$PSScriptRoot\rt_build.txt" | Where-Object { $_ -match 'error' }
}  # -NoBuild: several runs at once, after one that built
$env:FFXICHAIN_NOBOX = '1'; $env:FFXICHAIN_RELIEF = $Relief
$env:RT_ALL = if ($Dumps) { $Dumps } else { "$env:LOCALAPPDATA\FFXIChain\bumpsrc" }
$src = "$env:LOCALAPPDATA\FFXIChain\bumpsrc"
$a = (Get-ChildItem $src -Filter 's1_211391fd_*').FullName | Select-Object -First 1
$b = (Get-ChildItem $src -Filter 's1_*_512x256_f861165636*' | Where-Object { $_.Name -notmatch '211391fd' }).FullName | Select-Object -First 1
$z = if ($MapZ) { $MapZ } elseif ($env:FFXI_TEST_DDS) { $env:FFXI_TEST_DDS } else { (Get-ChildItem "C:\Program Files (x86)\PlayOnline\SquareEnix\PlayOnlineViewer\capture_202611*\tex_3BED888550E3A1CC.dds" | Select-Object -First 1).FullName }
if ($MapA) { $a = $MapA }
"A $a"; "B $b"; "Z $z"
$jobs = foreach ($r in 0, 1) {
    $t = Join-Path $env:TEMP "fxrelief_${Backend}${Tag}_$r"
    New-Item -ItemType Directory -Force "$t\out" | Out-Null
    Get-ChildItem "$t\out" -Filter *.raw | Remove-Item  # last run's pictures must not pass for this one's
    Copy-Item "$here\d3d8.dll", "$here\relieftest.exe" $t -Force
    $in = $false  # the default ini with this run's values
    $ini = foreach ($l in Get-Content (Join-Path $PSScriptRoot '..\ffxichain\payload\ffxigraphics.ini')) {
        if ($l -match '^\[') { $in = $l -eq '[Bump]' }
        if ($l -match '^Backend\s*=' -or ($in -and $l -match '^(Relief|Shade|Lamps|Extend|Strength)\s*=')) { continue }
        $l
        if ($l -eq '[Chain]') { "Backend = $Backend" }
        if ($l -eq '[Bump]') { "Strength = $Strength"; "Relief = $r"; 'Shade = 1'; 'Lamps = 1'; "Extend = $Extend" }
    }
    if ($ini -notcontains '[Chain]') { $ini += '[Chain]', "Backend = $Backend" }
    if ($ini -notcontains '[DXVK]') { $ini += '[DXVK]', 'dxvk.enableDescriptorHeap = False' }
    Set-Content "$t\ffxigraphics.ini" $ini -Encoding ascii
    Start-Process "$t\relieftest.exe" -ArgumentList "`"$t\d3d8.dll`" `"$t\out`" `"$a`" `"$b`" `"$z`"" -WorkingDirectory $t -PassThru -NoNewWindow -RedirectStandardOutput "$t\log.txt"
    if ($Backend -ne "dxvk") { Start-Sleep 8 }  # dgVoodoo copies must not unpack at the same moment
}
foreach ($j in $jobs) { if (-not $j.WaitForExit(90000)) { "timed out $($j.Id)"; $j.Kill() } }
foreach ($r in 0, 1) { Get-Content (Join-Path $env:TEMP "fxrelief_${Backend}${Tag}_$r\log.txt") }
