@echo off
rem Run this at the machine, screen unlocked, and stay there for about a minute.
rem First the Windows compositor is watched for stalls (needs Python), without
rem berth. Then a berth window appears: it measures frame pacing and key latency
rem and turns see-through for five seconds so you can check that transparency
rem works. It uses its own session, never one of yours. Build first.
setlocal
cd /d "%~dp0"
echo Stay at the screen and move the mouse now and then.
python -I tests\compositor_check.py 30 > tests\compositor.log
type tests\compositor.log
start "" /wait build\berth.exe --session screen-check --config build\check-screen.conf --script tests\screen-check.txt
type tests\screen-check.txt.log
build\berth.exe --kill --session screen-check
