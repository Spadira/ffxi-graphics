@echo off
rem FFXI Graphics Upgrade - installer / uninstaller (plain batch, built-in Windows tools only).
rem Started by install.bat or uninstall.bat:  ffxigfx.cmd install|uninstall ["FINAL FANTASY XI folder"]
rem   install:   finds the FFXI folders, backs up a d3d8.dll that isn't ours, copies the files in.
rem   uninstall: removes what install put there and puts the backed-up d3d8.dll back.
setlocal EnableExtensions EnableDelayedExpansion
set "MODE=%~1"
set "FILES=%~dp0..\files"
set "MARK=ffxigraphics-install.txt"
set "BAK=d3d8.dll.before-ffxigraphics"
set "VER=?"
if exist "%FILES%\VERSION.txt" set /p VER=<"%FILES%\VERSION.txt"
echo FFXI Graphics Upgrade !VER! - %MODE%
echo.

rem ------------------------------------------------------------ find the FINAL FANTASY XI folder
set "FFXI="
set "FROMREG="
if not "%~2"=="" set "FFXI=%~2"
if not defined FFXI (
    call :fromreg
    if defined FFXI set "FROMREG=1"
)
if defined FFXI call :normalize
if not defined FFXI (
    echo Couldn't find FINAL FANTASY XI automatically.
    echo Paste the path of your FINAL FANTASY XI folder ^(the one with FFXiMain.dll^) and press Enter,
    echo or close this and drag that folder onto install.bat / uninstall.bat.
    set /p "FFXI=Folder: "
    if defined FFXI set "FFXI=!FFXI:"=!"
    if defined FFXI call :normalize
)
if not defined FFXI (
    echo.
    echo No FINAL FANTASY XI folder found ^(it must contain FFXiMain.dll^). Nothing was changed.
    exit /b 1
)
rem The game loads d3d8.dll from the folder of the program that starts it (PlayOnlineViewer for pol.exe),
rem so both folders get a copy.
rem PlayOnlineViewer: beside FINAL FANTASY XI or one folder further up; else, only when the game folder
rem itself came from the registry, where the registry says (value 1000)
set "POL="
for %%p in ("!FFXI!\.." "!FFXI!\..\..") do (
    if not defined POL if exist "%%~fp\PlayOnlineViewer\pol.exe" set "POL=%%~fp\PlayOnlineViewer"
)
if not defined POL if defined FROMREG (
    call :polreg
    if defined POL if "!POL:~-1!"=="\" set "POL=!POL:~0,-1!"
    if defined POL if not exist "!POL!\pol.exe" set "POL="
)
set "DIRS="!FFXI!""
if defined POL set "DIRS=!DIRS! "!POL!""
for %%d in (!DIRS!) do echo   folder: %%~d
echo.

rem ------------------------------------------------------------ can we write there, and is the game closed?
for %%d in (!DIRS!) do (
    set "T=%%~d\ffxigfx-write-test.tmp"
    (echo x>"!T!") 2>nul
    if not exist "!T!" (
        echo Can't write to %%~d.
        echo Right-click %MODE%.bat and choose "Run as administrator". Nothing was changed.
        exit /b 1
    )
    del /q "!T!" >nul 2>&1
    if exist "%%~d\d3d8.dll" (
        2>nul (call;>>"%%~d\d3d8.dll") || (
            echo d3d8.dll in %%~d is in use. Close FFXI ^(and Windower/Ashita^) and run this again.
            exit /b 1
        )
    )
)

if /i "%MODE%"=="install" goto install
if /i "%MODE%"=="uninstall" goto uninstall
echo Unknown mode "%MODE%".
exit /b 1

rem ------------------------------------------------------------ install
:install
for %%d in (!DIRS!) do call :installdir "%%~d" || exit /b 1
copy /y "%FILES%\FFXIGraphics.exe" "!FFXI!\FFXIGraphics.exe" >nul || (echo Copying FFXIGraphics.exe failed. & exit /b 1)
rem a file copied out of a downloaded zip carries the "from the internet" mark; clear it so Windows doesn't block the program
type nul > "!FFXI!\FFXIGraphics.exe:Zone.Identifier" 2>nul
echo.
echo Done. Start FFXI as usual.
echo Settings: run FFXIGraphics.exe in !FFXI!
echo (most settings apply while the game is running).
exit /b 0

:installdir
set "D=%~1"
set "M_dll="
if exist "!D!\%MARK%" for /f "usebackq tokens=1,* delims==" %%a in ("!D!\%MARK%") do set "M_%%a=%%b"
set "CUR="
if exist "!D!\d3d8.dll" (
    call :hash "!D!\d3d8.dll"
    set "CUR=!H!"
)
if defined CUR if /i not "!CUR!"=="!M_dll!" if not exist "!D!\%BAK%" (
    copy /y "!D!\d3d8.dll" "!D!\%BAK%" >nul || (echo Backing up d3d8.dll in !D! failed. Nothing more was changed. & exit /b 1)
    echo   backed up the existing d3d8.dll as %BAK%
)
copy /y "%FILES%\d3d8.dll" "!D!\d3d8.dll" >nul || (echo Copying d3d8.dll to !D! failed. & exit /b 1)
copy /y "%FILES%\ffxi_zonelights.txt" "!D!\ffxi_zonelights.txt" >nul || (echo Copying ffxi_zonelights.txt failed. & exit /b 1)
if exist "!D!\ffxigraphics.ini" (
    copy /y "%FILES%\ffxigraphics.ini" "!D!\ffxigraphics.ini.new" >nul
    echo   kept your ffxigraphics.ini ^(the new default settings are in ffxigraphics.ini.new^)
) else (
    copy /y "%FILES%\ffxigraphics.ini" "!D!\ffxigraphics.ini" >nul
)
call :hash "!D!\d3d8.dll"
> "!D!\%MARK%" (
    echo version=!VER!
    echo dll=!H!
)
echo   installed in !D!
exit /b 0

rem ------------------------------------------------------------ uninstall
:uninstall
for %%d in (!DIRS!) do call :uninstalldir "%%~d"
if exist "!FFXI!\FFXIGraphics.exe" del /q "!FFXI!\FFXIGraphics.exe"
if exist "!FFXI!\ffxigraphics.defaults.ini" del /q "!FFXI!\ffxigraphics.defaults.ini"
if exist "%LOCALAPPDATA%\FFXIChain\" (
    rd /s /q "%LOCALAPPDATA%\FFXIChain" 2>nul
    echo   removed the unpacked files in %LOCALAPPDATA%\FFXIChain
)
echo.
echo Uninstalled. FFXI is back to how it was.
exit /b 0

:uninstalldir
set "D=%~1"
if not exist "!D!\%MARK%" (
    echo   nothing of ours in !D!
    exit /b 0
)
set "M_dll="
for /f "usebackq tokens=1,* delims==" %%a in ("!D!\%MARK%") do set "M_%%a=%%b"
set "CUR="
if exist "!D!\d3d8.dll" (
    call :hash "!D!\d3d8.dll"
    set "CUR=!H!"
)
if defined CUR (
    if /i "!CUR!"=="!M_dll!" (
        del /q "!D!\d3d8.dll"
    ) else (
        echo   d3d8.dll in !D! isn't the one we installed, so it was left alone
    )
)
if exist "!D!\%BAK%" if not exist "!D!\d3d8.dll" (
    ren "!D!\%BAK%" d3d8.dll
    echo   restored your previous d3d8.dll
)
if exist "!D!\ffxi_zonelights.txt" del /q "!D!\ffxi_zonelights.txt"
if exist "!D!\ffxigraphics.ini.new" del /q "!D!\ffxigraphics.ini.new"
if exist "!D!\ffxigraphics.ini" (
    if exist "!D!\ffxigraphics.ini.uninstalled" del /q "!D!\ffxigraphics.ini.uninstalled"
    ren "!D!\ffxigraphics.ini" ffxigraphics.ini.uninstalled
)
del /q "!D!\%MARK%"
echo   removed from !D! ^(your settings are kept as ffxigraphics.ini.uninstalled^)
exit /b 0

rem ------------------------------------------------------------ helpers
:fromreg
for %%k in (PlayOnlineUS PlayOnlineEU PlayOnline) do (
    for %%v in ("HKLM\SOFTWARE\WOW6432Node\%%k\InstallFolder" "HKLM\SOFTWARE\%%k\InstallFolder") do (
        if not defined FFXI for /f "tokens=2,*" %%a in ('reg query %%v /v 0001 2^>nul ^| findstr /c:"0001"') do set "FFXI=%%b"
    )
)
exit /b 0

:polreg
for %%k in (PlayOnlineUS PlayOnlineEU PlayOnline) do (
    for %%v in ("HKLM\SOFTWARE\WOW6432Node\%%k\InstallFolder" "HKLM\SOFTWARE\%%k\InstallFolder") do (
        if not defined POL for /f "tokens=2,*" %%a in ('reg query %%v /v 1000 2^>nul ^| findstr /c:"1000"') do set "POL=%%b"
    )
)
exit /b 0

rem Accepts the FINAL FANTASY XI folder itself or a folder above it; FFXI ends up empty when none has FFXiMain.dll.
:normalize
if "!FFXI:~-1!"=="\" set "FFXI=!FFXI:~0,-1!"
set "FOUND="
for %%c in ("!FFXI!" "!FFXI!\FINAL FANTASY XI" "!FFXI!\SquareEnix\FINAL FANTASY XI" "!FFXI!\Game\SquareEnix\FINAL FANTASY XI") do (
    if not defined FOUND if exist "%%~c\FFXiMain.dll" set "FOUND=%%~fc"
)
set "FFXI=!FOUND!"
exit /b 0

rem SHA-256 of %1 into H (certutil ships with Windows).
:hash
set "H="
for /f "skip=1 delims=" %%h in ('certutil -hashfile "%~1" SHA256 2^>nul') do if not defined H set "H=%%h"
if defined H set "H=!H: =!"
exit /b 0
