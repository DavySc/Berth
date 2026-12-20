@echo off
rem Usage:  build.bat          release build into build\
rem         build.bat test     also build and run the unit tests
rem         build.bat asan     AddressSanitizer build into build-asan\, and unit tests
rem         build.bat analyze  MSVC static analysis, into build-analyze\
rem         build.bat fuzz     the libFuzzer targets, into build-fuzz\
rem         build.bat check    everything above, then run it all (tests\check.py)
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
if "%1"=="check" goto check
if "%1"=="fuzz" goto fuzz
set OUT=build
set OPT=/O2 /Zi
if "%1"=="asan" (set OUT=build-asan& set OPT=/Od /Zi /fsanitize=address)
if "%1"=="analyze" (set OUT=build-analyze& set OPT=/O2 /analyze)
if not exist %OUT% mkdir %OUT%
rem A session host or a demo agent may still be running from the last build. A
rem running exe cannot be overwritten but it can be renamed, so the sessions
rem survive a rebuild.
del /q %OUT%\berth-old-*.exe %OUT%\demo-old-*.exe %OUT%\berthctl-old-*.exe %OUT%\lb-old-*.exe >nul 2>nul
if exist %OUT%\berth.exe ren %OUT%\berth.exe berth-old-%RANDOM%.exe >nul 2>nul
if exist %OUT%\demo-agent.exe ren %OUT%\demo-agent.exe demo-old-%RANDOM%.exe >nul 2>nul

fxc /nologo /T vs_4_0 /E vs_main /Vn cell_vs /Fh %OUT%\cell_vs.h src\cell.hlsl >nul || exit /b 1
fxc /nologo /T ps_4_0 /E ps_main /Vn cell_ps /Fh %OUT%\cell_ps.h src\cell.hlsl >nul || exit /b 1

rc /nologo /fo %OUT%\berth.res res\berth.rc || exit /b 1

set CFLAGS=/nologo /std:c11 /W4 /WX /sdl /utf-8 /MD %OPT% /D_CRT_SECURE_NO_WARNINGS /I vendor\ghostty-vt\include /I %OUT% /Fo%OUT%\ /Fd%OUT%\

rem SQLite (the task log and the board) is compiled on its own, once, without /WX (its code is not ours to fix)
if not exist %OUT%\sqlite3.obj cl /nologo /std:c11 /W3 /O2 /MD /DSQLITE_THREADSAFE=0 /DSQLITE_OMIT_LOAD_EXTENSION /c vendor\sqlite\sqlite3.c /Fo%OUT%\sqlite3.obj /Fd%OUT%\sqlite3.pdb || exit /b 1
cl %CFLAGS% src\main.c src\pane.c src\client.c src\host.c src\link.c src\pty.c src\queue.c src\session.c src\mirror.c src\term.c src\wire.c src\workspace.c src\text.c src\frame.c src\keymap.c src\search.c src\copymode.c src\pointer.c src\urls.c src\modes.c src\input.c src\mouse.c src\render.c src\glyph.c src\gpu.c src\palette.c src\boardwin.c src\script.c ^
   src\settings.c src\theme.c src\layout.c src\status.c src\focushist.c src\envblock.c src\undoclose.c src\board.c src\boardcols.c src\agents.c src\importer.c %OUT%\sqlite3.obj %OUT%\berth.res ^
   /Fe%OUT%\berth.exe /link /DEBUG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS user32.lib gdi32.lib usp10.lib dwmapi.lib shell32.lib advapi32.lib d3d11.lib dxguid.lib ^
   vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
cl %CFLAGS% src\demo_agent.c /Fe%OUT%\demo-agent.exe /link /INCREMENTAL:NO || exit /b 1
rem berthctl: a console program, so that a shell waits for it and sees its exit code
if exist %OUT%\berthctl.exe ren %OUT%\berthctl.exe berthctl-old-%RANDOM%.exe >nul 2>nul
cl %CFLAGS% src\ctl_main.c src\ctl.c src\envblock.c src\link.c src\queue.c src\wire.c src\status.c /Fe%OUT%\berthctl.exe /link /INCREMENTAL:NO /SUBSYSTEM:CONSOLE advapi32.lib || exit /b 1
if exist %OUT%\lb.exe ren %OUT%\lb.exe lb-old-%RANDOM%.exe >nul 2>nul
cl %CFLAGS% src\lb_main.c src\lb.c src\lb_live.c src\agents.c src\importer.c src\envblock.c %OUT%\sqlite3.obj /Fe%OUT%\lb.exe /link /INCREMENTAL:NO /SUBSYSTEM:CONSOLE || exit /b 1
rem DLLs and the console host are in use while berth runs: copy only what differs
for %%f in (vendor\ghostty-vt\bin\ghostty-vt.dll vendor\conpty\conpty.dll vendor\conpty\OpenConsole.exe) do (
  fc /b %%f %OUT%\%%~nxf >nul 2>nul || copy /Y %%f %OUT%\ >nul || exit /b 1
)

rem zap, the default shell, is built and installed separately: refresh the bundled copy when there is one
if exist "%LOCALAPPDATA%\Programs\zap\zap.exe" fc /b "%LOCALAPPDATA%\Programs\zap\zap.exe" %OUT%\zap.exe >nul 2>nul || copy /Y "%LOCALAPPDATA%\Programs\zap\zap.exe" %OUT%\ >nul

rem the sanitizer's runtime, so the build runs outside this environment too
if "%1"=="asan" for %%f in (clang_rt.asan_dynamic-x86_64.dll) do copy /Y "%%~$PATH:f" %OUT%\ >nul || exit /b 1

if "%1"=="test" goto unit
if "%1"=="asan" goto unit
if "%1"=="analyze" goto unit
goto built
:unit
cl %CFLAGS% tests\test_core.c src\settings.c src\theme.c src\layout.c src\status.c src\wire.c src\workspace.c src\text.c src\queue.c src\focushist.c src\envblock.c src\undoclose.c /Fe%OUT%\test_core.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_core.exe || exit /b 1
rem berthctl's arguments, requests and answers, without a pipe.
cl %CFLAGS% tests\test_ctl.c src\ctl.c src\envblock.c src\wire.c src\status.c /Fe%OUT%\test_ctl.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_ctl.exe || exit /b 1
rem What a window looks like, without one.
cl %CFLAGS% tests\test_frame.c src\frame.c src\boardcols.c src\settings.c src\theme.c src\layout.c src\status.c src\text.c /Fe%OUT%\test_frame.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_frame.exe || exit /b 1
rem Keys, copy mode, search, mouse and links, on real terminals without a window.
cl %CFLAGS% tests\test_modes.c src\keymap.c src\copymode.c src\search.c src\pointer.c src\urls.c src\term.c src\text.c src\settings.c src\theme.c src\status.c /Fe%OUT%\test_modes.exe /link /INCREMENTAL:NO vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
%OUT%\test_modes.exe || exit /b 1
rem The session host and the window's copy, through random histories.
cl %CFLAGS% tests\sim.c src\session.c src\mirror.c src\term.c src\wire.c src\status.c src\settings.c src\theme.c src\text.c /Fe%OUT%\sim.exe /link /INCREMENTAL:NO vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
%OUT%\sim.exe || exit /b 1
rem What a control connection may ask of the session host, on real terminals without a pipe.
cl %CFLAGS% tests\test_control.c src\session.c src\mirror.c src\term.c src\wire.c src\status.c src\settings.c src\theme.c src\text.c /Fe%OUT%\test_control.exe /link /INCREMENTAL:NO vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
%OUT%\test_control.exe || exit /b 1
rem The conformance tables: this build against the portable spec in tests\conformance.
cl %CFLAGS% tests\test_board.c src\board.c src\boardcols.c src\lb.c src\agents.c src\importer.c %OUT%\sqlite3.obj /Fe%OUT%\test_board.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_board.exe || exit /b 1

cl %CFLAGS% tests\test_lb.c src\lb.c src\lb_live.c src\agents.c src\importer.c %OUT%\sqlite3.obj /Fe%OUT%\test_lb.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_lb.exe || exit /b 1
cl %CFLAGS% tests\test_agents.c src\agents.c src\importer.c src\lb.c src\lb_live.c %OUT%\sqlite3.obj /Fe%OUT%\test_agents.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_agents.exe || exit /b 1
cl %CFLAGS% tests\test_importer.c src\importer.c src\agents.c src\lb.c src\lb_live.c %OUT%\sqlite3.obj /Fe%OUT%\test_importer.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_importer.exe || exit /b 1
cl %CFLAGS% tests\test_checks.c src\board.c src\boardcols.c src\importer.c src\agents.c src\lb.c src\lb_live.c %OUT%\sqlite3.obj /Fe%OUT%\test_checks.exe /link /INCREMENTAL:NO || exit /b 1
%OUT%\test_checks.exe || exit /b 1

cl %CFLAGS% tests\test_conformance.c src\conformance.c src\term.c src\text.c src\settings.c src\theme.c src\status.c /Fe%OUT%\test_conformance.exe /link /INCREMENTAL:NO vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
%OUT%\test_conformance.exe || exit /b 1
rem The pipe's server end, built with the switch that makes the identity lookup fail.
if not exist %OUT%\tl mkdir %OUT%\tl
cl %CFLAGS% /Fo%OUT%\tl\ /DBERTH_TESTING tests\test_link.c src\link.c src\queue.c src\wire.c /Fe%OUT%\test_link.exe /link /INCREMENTAL:NO advapi32.lib || exit /b 1
%OUT%\test_link.exe || exit /b 1
:built
echo built %OUT%\berth.exe
exit /b 0

:fuzz
if not exist build-fuzz mkdir build-fuzz
set FFLAGS=/nologo /std:c11 /W4 /WX /sdl /utf-8 /Zi /fsanitize=fuzzer /fsanitize=address /D_CRT_SECURE_NO_WARNINGS /I vendor\ghostty-vt\include /Fobuild-fuzz\ /Fdbuild-fuzz\
cl %FFLAGS% tests\fuzz_config.c src\settings.c src\theme.c /Febuild-fuzz\fuzz_config.exe || exit /b 1
cl %FFLAGS% tests\fuzz_text.c src\text.c /Febuild-fuzz\fuzz_text.exe || exit /b 1
cl %FFLAGS% tests\fuzz_wire.c src\wire.c src\workspace.c src\layout.c src\status.c /Febuild-fuzz\fuzz_wire.exe || exit /b 1
rem the table reader needs the terminal wrappers the runner uses
cl %FFLAGS% tests\fuzz_conformance.c src\conformance.c src\term.c src\text.c src\settings.c src\theme.c src\status.c /Febuild-fuzz\fuzz_conformance.exe /link vendor\ghostty-vt\lib\ghostty-vt.lib || exit /b 1
copy /Y vendor\ghostty-vt\bin\ghostty-vt.dll build-fuzz\ >nul || exit /b 1
for %%f in (clang_rt.asan_dynamic-x86_64.dll) do copy /Y "%%~$PATH:f" build-fuzz\ >nul || exit /b 1
echo built build-fuzz\fuzz_*.exe
exit /b 0

:check
python -I tests\check.py %2 %3 %4 %5
exit /b %errorlevel%
