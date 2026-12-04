@echo off
rem Smoke test for the airliner wing collision build.
rem The debug console is only allocated when the game is started with -console,
rem so use this launcher instead of double-clicking the exe directly.
setlocal
cd /d "%~dp0.."
if not exist "reVC-HunterTest.exe" (
  echo ERROR: reVC-HunterTest.exe not found in the game root.
  echo Build it first: python build\run_build.py
  pause
  exit /b 1
)
echo Starting reVC-HunterTest.exe with -console ...
echo.
echo EXPECTED LINE IN THE CONSOLE WINDOW:
echo   [airliner] wing collision added: 81 spheres (was 23), box x -17.20..17.20
echo.
echo Then fly the airliner low past a building and check that the wingtips
echo stop at the wall instead of passing through it.
echo.
start "" /WAIT "reVC-HunterTest.exe" -console
endlocal
