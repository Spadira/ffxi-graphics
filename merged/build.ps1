# Builds the merged ffxichain d3d8.dll: d3d8to9 (FFXICHAIN) + the add-on (FFXICHAIN_MERGED) +
# loader, with dgVoodoo and the default ini from ..\ffxichain\payload (run ..\ffxichain\stage.py
# first if those change). The build id is a hash of every input, so each build gets its own cache.
# -Share: the build for passing on (..\package\make_package.py runs it): no dgVoodoo (it may not be
# redistributed; DXVK always), the default ini from share\ffxigraphics.ini, output in share\. It leaves
# payload_id.h and d3d8.dll of the normal build alone.
param([switch]$Share)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$src = Join-Path $here '..\d3d8to9\source'
$addon = Join-Path $here '..\d3d9bias'
# Every file that can end up in the DLL is hashed, found by pattern so a new module can't be forgotten:
# the converter sources, every .cpp/.inc/.h/.hlsl of the add-on (smaa\ and vk\ headers included), the
# loader, its resources and the embedded payload. Sorted by path so the id doesn't depend on directory order.
$inputs = @(Get-ChildItem $src -File) +
    @(Get-ChildItem $addon -Recurse -File -Include *.cpp, *.inc, *.h, *.hpp, *.hlsl) +
    @(Get-Item "$here\merged.cpp", "$here\merged.def", "$here\merged.rc",
        "$here\..\ffxichain\payload\dxvk_d3d9.dll", "$here\..\ffxichain\payload\dxvk_d3d8.dll")
if ($Share) { $inputs += @(Get-Item "$here\share\ffxigraphics.ini") }
else { $inputs += @(Get-Item "$here\..\ffxichain\payload\real_d3d9.dll", "$here\..\ffxichain\payload\ffxigraphics.ini") }
$inputs = $inputs | Sort-Object FullName -Unique
# relief_vs.h / relief_ps.h are made by hand (d3d9bias\build_shaders.py): an older one than its source builds and tests fine, with the old shader
foreach ($k in 'vs', 'ps') { if ((Get-Item "$addon\relief_$k.h").LastWriteTime -lt (Get-Item "$addon\relief.hlsl").LastWriteTime) { throw "relief_$k.h is older than relief.hlsl: compile it first" } }
$md5 = [Security.Cryptography.MD5]::Create()
$all = New-Object IO.MemoryStream
foreach ($f in $inputs) { $b = [IO.File]::ReadAllBytes($f.FullName); $all.Write($b, 0, $b.Length) }
if ($Share) { $b = [Text.Encoding]::ASCII.GetBytes('share build: no dgVoodoo'); $all.Write($b, 0, $b.Length) }
$id = (($md5.ComputeHash($all.ToArray()) | ForEach-Object { $_.ToString('x2') }) -join '').Substring(0, 12)
if ($Share) {
    # the id reaches merged.cpp through a forced include, so the normal build's payload_id.h stays as it is
    Set-Content "$here\share\share_id.h" "#define CHAIN_ID `"$id`"" -Encoding ascii
    $out = 'share\d3d8.dll'; $res = 'share\merged.res'
    $rcx = '/d FFXICHAIN_NO_DGVOODOO /fo share\merged.res '
    $clx = "/DFFXICHAIN_NO_DGVOODOO /I. /FIshare\share_id.h /Foshare\ /Fdshare\ "
} else {
    Set-Content "$here\payload_id.h" "#define CHAIN_ID `"$id`"" -Encoding ascii
    $out = 'd3d8.dll'; $res = 'merged.res'; $rcx = ''; $clx = ''
}
$anyfps = if ($Share) { 'share\anyfps.obj' } else { 'anyfps.obj' }
Remove-Item (Join-Path $here $anyfps) -ErrorAction SilentlyContinue  # a failed compile must not link the last one
$started = Get-Date
$vc = & (Join-Path $PSScriptRoot 'vcvars.ps1')
# Relative paths, and /PDBALTPATH below: the compiler writes source and .pdb paths into the DLL, and full ones would tell every
# player the builder's folder and user name.
$rs = '..\d3d8to9\source'; $ra = '..\d3d9bias'
$cpp = (Get-ChildItem $src -Filter *.cpp | ForEach-Object { "$rs\$($_.Name)" }) -join ' '
$cmd = "call `"$vc`" >nul 2>nul & cd /d `"$here`" & rc /nologo $rcx merged.rc & " +
    # TrueFPS's engine needs /EHa, C++20 and /fp:precise: its own object
    "cl /nologo /c /O2 /EHa /std:c++20 /fp:precise /MT /W1 /Zi $clx$ra\truefps\anyfps.cpp & " +
    "cl /nologo /O2 /EHsc /MT /W1 /Zi /LD /DFFXICHAIN /DD3D8TO9NOLOG /DFFXICHAIN_MERGED $clx/I$rs /I$ra /I$ra\vk " +
    "merged.cpp $ra\d3d9bias.cpp $cpp $anyfps $res /Fe:$out /link /DEBUG /PDBALTPATH:%_PDB% /OPT:REF /DEF:merged.def user32.lib shell32.lib gdi32.lib & exit"
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"($cmd) > `"$here\build_out.txt`" 2>&1`"" -PassThru -NoNewWindow
if (-not $p.WaitForExit(280000)) { throw 'build timed out' }
Get-Content "$here\build_out.txt" | Where-Object { $_ -match 'error|warning C4|Creating' } | Select-Object -First 30
# a failed compile leaves the previous DLL in place: never report it as this build
$dll = Get-Item (Join-Path $here $out) -ErrorAction SilentlyContinue
if (-not $dll -or $dll.LastWriteTime -lt $started -or (Select-String -Path "$here\build_out.txt" -Pattern ' error ' -Quiet)) {
    throw "build FAILED (see build_out.txt); $out is not build $id"
}
if ($Share) { Set-Content "$here\share\build_id.txt" $id -Encoding ascii }
"build id $id"
