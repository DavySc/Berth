@echo off
rem Usage:  build.bat          release build into build\
rem         build.bat test     also build and run the unit tests
rem         build.bat asan     AddressSanitizer build into build-asan\
rem         build.bat analyze  MSVC static analysis
rem Pixel check of lines and box characters: python -I tests\check_lines.py
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if %errorlevel%==0 goto have_cl
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Visual Studio with the C++ workload is required & exit /b 1)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSDIR=%%i"
rem vcvars looks for vswhere on PATH
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

:have_cl
set OUT=build
set OPT=/O2
if "%1"=="asan" (set OUT=build-asan& set OPT=/Od /Zi /fsanitize=address)
if "%1"=="analyze" (set OUT=build-analyze& set OPT=/O2 /analyze)
if not exist %OUT% mkdir %OUT%
rem A session host or a demo agent may still be running from the last build. A
rem running exe cannot be overwritten but it can be renamed, so the sessions
rem survive a rebuild.
del /q %OUT%\berth-old-*.exe %OUT%\demo-old-*.exe >nul 2>nul
if exist %OUT%\berth.exe ren %OUT%\berth.exe berth-old-%RANDOM%.exe >nul 2>nul
if exist %OUT%\demo-agent.exe ren %OUT%\demo-agent.exe demo-old-%RANDOM%.exe >nul 2>nul

fxc /nologo /T vs_4_0 /E vs_main /Vn cell_vs /Fh %OUT%\cell_vs.h src\cell.hlsl >nul || exit /b 1
fxc /nologo /T ps_4_0 /E ps_main /Vn cell_ps /Fh %OUT%\cell_ps.h src\cell.hlsl >nul || exit /b 1

set CFLAGS=/nologo /std:c11 /W4 /WX /sdl /utf-8 /MD %OPT% /D_CRT_SECURE_NO_WARNINGS /I vendor\ghostty-vt\include /I %OUT% /Fo%OUT%\ /Fd%OUT%\

cl %CFLAGS% src\main.c src\pane.c src\client.c src\host.c src\link.c src\pty.c src\term.c src\wire.c src\workspace.c src\text.c src\find.c src\copymode.c src\input.c src\mouse.c src\render.c src\glyph.c src\gpu.c src\palette.c src\script.c ^
   src\settings.c src\theme.c src\layout.c src\status.c ^
   /Fe%OUT%\berth.exe /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib dwmapi.lib shell32.lib advapi32.lib d3d11.lib dxguid.lib ^
   vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
cl %CFLAGS% src\demo_agent.c /Fe%OUT%\demo-agent.exe || exit /b 1
rem DLLs and the console host are in use while berth runs: copy only what differs
for %%f in (vendor\ghostty-vt\bin\ghostty-vt.dll vendor\conpty\conpty.dll vendor\conpty\OpenConsole.exe) do (
  fc /b %%f %OUT%\%%~nxf >nul 2>nul || copy /Y %%f %OUT%\ >nul || exit /b 1
)

if "%1"=="test" (
  cl %CFLAGS% tests\test_core.c src\settings.c src\theme.c src\layout.c src\status.c src\wire.c src\workspace.c src\text.c /Fe%OUT%\test_core.exe || exit /b 1
  %OUT%\test_core.exe || exit /b 1
)
echo built %OUT%\berth.exe
