@echo off
setlocal
rem Build reVC (Debug / D3D9 / amd64) with the beach crowd changes.
rem
rem The Debug amd64 configuration writes to OutDir "..", i.e. the repo root, which
rem would overwrite the shipped reVC.exe. This script redirects OutDir to
rem build\beach-build\ so the official binary stays untouched, matching the
rem delivery discipline used by the earlier test builds.
rem
rem Double-click to run. Override MSBUILD_EXE if the compiler lives elsewhere.

for %%i in ("%~dp0..") do set "ROOT=%%~fi"
set "MSB=%MSBUILD_EXE%"
if "%MSB%"=="" set "MSB=E:\VisualStudio\MSBuild\Current\Bin\MSBuild.exe"
if not exist "%MSB%" (
    echo [build] MSBuild not found at %MSB%
    echo [build] Set MSBUILD_EXE to the full path of MSBuild.exe and retry.
    exit /b 1
)

cd /d "%ROOT%"
echo [build] root: %ROOT%
echo [build] config: Debug win-amd64-librw_d3d9-oal ^| x64
echo [build] output: build\beach-build\
echo.

"%MSB%" "build\reVC.vcxproj" /p:Configuration="Debug win-amd64-librw_d3d9-oal" /p:Platform=x64 /p:OutDir="%ROOT%\build\beach-build\\" /m /v:m /nologo
if errorlevel 1 (
    echo.
    echo [build] FAILED - see the errors above.
    exit /b 1
)

echo.
echo [build] OK
echo [build] exe: %ROOT%\build\beach-build\reVC.exe
echo [build] copy it to the repo root as reVC-HunterTest.exe to test
exit /b 0
