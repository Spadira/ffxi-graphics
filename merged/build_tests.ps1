# Compiles the test programs next to their sources (32-bit, like the game). Usage: build_tests.ps1
# Each .cpp explains what it checks and how to call it; docs\TESTING.md has the overview.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vc = & (Join-Path $here 'vcvars.ps1')
$tests = 'smoketest', 'fftest', 'bumptest', 'relieftest', 'sbtest', 'shadowtest', 'mipfix_test', 'regtest'
$cl = ($tests | ForEach-Object { "cl /nologo /EHsc /W1 /I..\d3d8to9\source /I..\d3d9bias $_.cpp user32.lib advapi32.lib" }) -join ' & '
$tests | ForEach-Object { Remove-Item (Join-Path $here "$_.exe") -ErrorAction SilentlyContinue }  # so an old one can't pass for a new one
$log = Join-Path $here 'tests_build.txt'
$p = Start-Process $env:ComSpec -ArgumentList "/s /c `"(call `"$vc`" >nul 2>nul & cd /d `"$here`" & $cl) > `"$log`" 2>&1`"" -PassThru -NoNewWindow
if (-not $p.WaitForExit(280000)) { throw 'build timed out' }
if (Select-String -Path $log -Pattern ' error ' -Quiet) { Select-String -Path $log -Pattern ' error '; throw "a test did not compile, see $log" }
$missing = $tests | Where-Object { -not (Test-Path (Join-Path $here "$_.exe")) }
if ($missing) { Get-Content $log -TotalCount 20; throw "not built: $($missing -join ', '), see $log" }
"built: $($tests -join ', ')"
