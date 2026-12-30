# Prints the path of vcvars32.bat (the 32-bit compiler environment; FFXI is a 32-bit program) of the newest
# Visual Studio or Build Tools with the C++ tools. The build and test scripts here all ask this one.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$root = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1 }
$bat = if ($root) { Join-Path $root 'VC\Auxiliary\Build\vcvars32.bat' }
if (-not $bat -or -not (Test-Path $bat)) { throw 'No Visual Studio C++ tools found: install "Desktop development with C++" (Visual Studio or Build Tools).' }
$bat
