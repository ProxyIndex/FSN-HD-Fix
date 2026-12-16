@echo off
setlocal
set "GAME=%~dp0"
echo ============================================================
echo  fsn-hd-fix uninstaller
echo  Folder: %GAME%
echo ============================================================
echo.

if exist "%GAME%opengl32.dll" (
  del /f /q "%GAME%opengl32.dll"
  if not exist "%GAME%opengl32.dll" echo [OK] Removed opengl32.dll
) else (
  echo [--] opengl32.dll not found here
)
if exist "%GAME%fsn_patch.ini" (
  del /f /q "%GAME%fsn_patch.ini"
  echo [OK] Removed fsn_patch.ini
)
if exist "%GAME%fsn_gl_trace.log" del /f /q "%GAME%fsn_gl_trace.log"
if exist "%GAME%fsn_shaders.log" del /f /q "%GAME%fsn_shaders.log"
if exist "%GAME%fsn_gl_crash.log" del /f /q "%GAME%fsn_gl_crash.log"
if exist "%GAME%fsn_proxy_debug.on" del /f /q "%GAME%fsn_proxy_debug.on"
del /f /q "%GAME%fsn_comp_p*.raw" >nul 2>nul
del /f /q "%GAME%fsn_dump_p*.raw" >nul 2>nul

if exist "%TEMP%\fsn_hd_fix" (
  rmdir /s /q "%TEMP%\fsn_hd_fix"
  echo [OK] Removed temporary cache "%TEMP%\fsn_hd_fix"
)
if exist "%TEMP%\fsn_hd_text" (
  rmdir /s /q "%TEMP%\fsn_hd_text"
  echo [OK] Removed legacy temporary cache "%TEMP%\fsn_hd_text"
)

echo.
echo Done. The game will use the system OpenGL again; saves, achievements
echo and game files were never modified. You can now delete uninstall.bat.
echo.
pause
endlocal
