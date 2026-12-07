@echo off
rem Run this at the machine, screen unlocked. A berth window appears for a few
rem seconds: it measures frame pacing and key latency, then turns see-through for
rem five seconds so you can check that transparency works. Build first.
setlocal
cd /d "%~dp0"
start "" /wait build\berth.exe --config build\check-screen.conf --script tests\screen-check.txt
type tests\screen-check.txt.log
