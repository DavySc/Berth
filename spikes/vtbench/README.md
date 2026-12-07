# vtbench — libghostty-vt throughput and render-walk cost (Windows x64)

Files here:
- `vtbench.c`        the harness (plain C11, one file)
- `vtbench.exe`     built with `zig cc -target x86_64-windows-gnu` against libghostty-vt 1.0.3 (`ReleaseFast`)
- `ghostty-vt.dll`  the matching DLL — keep it next to the exe
- `vtbench.pdb`     debug symbols

## Run (on Windows x64)
    vtbench.exe                 synthetic plain + SGR-heavy workloads, 64 MiB each
    vtbench.exe some.log        feed your own capture (e.g. `cargo build` output saved to a file)

Output per workload: parse-only MiB/s, parse+render-walk MiB/s, and microseconds per
"frame" (one frame = one 64 KiB pty chunk followed by a render-state update and a walk of
every dirty row's cells: grapheme length, fg, bg). Runs the same on Linux for comparison.

## Rebuild with MSVC
    cl /std:c11 /O2 /W4 vtbench.c /I<include> <ghostty-vt.lib>

## Reference numbers (Linux, this container, ReleaseFast — Windows numbers not yet measured)
    plain      parse ~800 MiB/s | with walk ~450 MiB/s | ~74 us/frame, 4800 cells/frame
    sgr-heavy  parse ~137 MiB/s | with walk ~107 MiB/s | ~85 us/frame, 4800 cells/frame
