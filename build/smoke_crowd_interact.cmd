@echo off
rem Smoke test for crowd interaction (weapon hit / explosion / vehicle contact).
rem The debug console is only allocated when the game is started with -console.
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
echo Go to Ocean Beach and test:
echo   1. Snipe a pedestrian far enough that it is still an instanced mesh.
echo   2. Throw a grenade or fire a rocket into the distant crowd.
echo   3. Drive a car through the crowd.
echo.
echo EXPECTED LINE IN THE CONSOLE WINDOW when a hit promotes a low-LOD record:
echo   [beach-event] interact promoted=N pinned=M
echo.
echo A/B switch: add -nocrowdinteract to restore the old scenery-only behaviour.
echo.
start "" /WAIT "reVC-HunterTest.exe" -console
endlocal
