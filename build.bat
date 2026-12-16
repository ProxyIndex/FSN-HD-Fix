@echo off
setlocal
cd /d "%~dp0"

rem Locate Visual Studio (Build Tools included) via vswhere
set "VSPATH="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
)
if defined VSPATH if exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if not defined VSPATH if exist "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul

where cl >nul 2>nul
if errorlevel 1 (
  echo [ERROR] MSVC x64 toolchain not found. Install Visual Studio Build Tools ^(C++ workload^).
  exit /b 1
)

if not exist build mkdir build
if not exist dist mkdir dist

python src\gen_all.py build || goto :fail
rc /nologo /fo build\embed.res src\embed.rc || goto :fail
ml64 /nologo /c /Fo build\stubs.obj build\stubs.asm || goto :fail
cl /nologo /LD /O2 /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I build src\opengl32_proxy.cpp build\stubs.obj build\embed.res /link /DEF:build\opengl32_proxy.def /OUT:build\opengl32.dll user32.lib || goto :fail

copy /y build\opengl32.dll dist\opengl32.dll >nul
if not exist dist\fsn_patch.ini copy /y fsn_patch.ini dist\fsn_patch.ini >nul
if not exist dist\uninstall.bat copy /y uninstall.bat dist\uninstall.bat >nul
if not exist dist\README.txt copy /y README.txt dist\README.txt >nul
echo.
echo BUILD OK: dist\opengl32.dll
exit /b 0

:fail
echo.
echo BUILD FAILED
exit /b 1
