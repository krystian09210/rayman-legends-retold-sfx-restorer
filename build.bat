@echo off
setlocal
rem Build RLR_SFX_Restore.asi (x64, MSVC Build Tools 2022).
cd /d "%~dp0"

set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo ERROR: vcvars64.bat not found at "%VCVARS%"
    exit /b 1
)

if not exist "build" mkdir "build"
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

cl /nologo /LD /O2 /MT /EHsc /W3 /std:c++17 /I"source" "source\main.cpp" ^
   /Fo"build\\" /Fe"build\RLR_SFX_Restore.asi" ole32.lib winmm.lib avrt.lib advapi32.lib
if errorlevel 1 exit /b 1

echo.
echo Built: %~dp0build\RLR_SFX_Restore.asi
