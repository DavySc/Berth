# Measurements

Machine: i7-12700H laptop, RTX 3080 Ti Laptop (the adapter used), Windows 11
build 26100, MSVC 19.50 (`/O2`), libghostty-vt 1.0.3. Single sessions, nothing
else controlled; treat as rough.

## Frame cost: old GDI renderer against the D3D11 one
`bench 200` in a script: the whole window redrawn 200 times with identical
content. D3D11 includes waiting for the GPU to finish, not presenting. GDI draws
to a memory bitmap, without copying it to the window, so it is flattered.

| Grid | Content | GDI | D3D11 total | D3D11 CPU p50 / p99 |
| --- | --- | --- | --- | --- |
| 111x25 | nearly empty | 1.84 ms | 0.31 ms | 0.10 / 0.24 ms |
| 111x25 | dense colored text | 7.02 ms | 0.41 ms | 0.17 / 0.37 ms |
| 146x30 | nearly empty | 2.34 ms | 0.49 ms | 0.16 / 0.32 ms |
| 146x30 | dense colored text | 10.58 ms | 0.65 ms | 0.28 / 0.53 ms |
| 271x59 (6 pt) | nearly empty | 3.24 ms | 0.87 ms | 0.54 / 0.71 ms |
| 271x59 (6 pt) | dense colored text | 23.80 ms | 1.69 ms | 0.99 / 1.38 ms |

For scale: one refresh is 16.7 ms at 60 Hz and 2.8 ms at 360 Hz.

First sight of a glyph costs more: a screen of about 1000 new CJK characters
took roughly 300 ms the first time and 55 ms with GDI's own font cache warm.

## Visible window, **taken with the screen locked**
No compositor was running, so presents were not paced to a display. Redo with
`check-screen.bat`.

| What | Value |
| --- | --- |
| Key typed to frame presented, cmd, 100 keys | median 0.5 to 0.6 ms, 90% 0.8 to 1.4 ms, worst 14 ms |
| CPU per frame during the 20 MB flood | p50 0.13 ms, p99 0.18 ms |
| Present rate, back to back | about 1700 per second on a 60 Hz monitor (not paced) |

The latency includes the ConPTY round trip. It excludes the compositor, scanout
and the keyboard, so it is not key-to-pixel latency.

## Memory and idle, visible window, one cmd pane
| Renderer | Working set | Private | CPU in 6 idle seconds |
| --- | --- | --- | --- |
| GDI | 12 MB | 4 MB | 0 ms |
| D3D11 | 40 MB | 71 MB | 0 ms |

## Library alone (`spikes/vtbench`, 120x40, 64 KiB chunks)
| Workload | Parse | Parse + render walk | Walk per frame |
| --- | --- | --- | --- |
| plain | 665 MiB/s | 307 MiB/s | 101 us |
| SGR heavy | 122 MiB/s | 94 MiB/s | 102 us |

## Output flood: `cmd /c type` of a 20.1 MB text file, 127x30
Measured with the GDI build and a hidden window, so painting is not in it.

| Setup | Time |
| --- | --- |
| In-box ConPTY, output discarded (no terminal at all) | 15.5 s, 17.0 s |
| berth, 4 KB output pipe | 18.8 s to 20.3 s (4 runs) |
| berth, 1 MB output pipe | 17.4 s to 18.8 s (3 runs) |

ConPTY delivered about 78 bytes per read. A bundled, newer ConPTY is the obvious
thing to try; not tested.

## Not measured
Ghostty itself (no native Windows build), Windows Terminal, true key-to-pixel
latency, GPU load and power draw, startup time.
