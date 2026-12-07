# Measurements

Machine: i7-12700H laptop, Windows 11 build 26100, MSVC 19.50 (`/O2`),
libghostty-vt 1.0.3. Single sessions, nothing else controlled; treat as rough.

## Library alone (`spikes/vtbench`, 120x40, 64 KiB chunks)
| Workload | Parse | Parse + render walk | Walk per frame |
| --- | --- | --- | --- |
| plain | 665 MiB/s | 307 MiB/s | 101 us |
| SGR heavy | 122 MiB/s | 94 MiB/s | 102 us |

## Output flood: `cmd /c type` of a 20.1 MB text file, 127x30
| Setup | Time |
| --- | --- |
| In-box ConPTY, output discarded (no terminal at all) | 15.5 s, 17.0 s |
| berth, hidden window, 4 KB output pipe | 18.8 s to 20.3 s (4 runs) |
| berth, hidden window, 1 MB output pipe | 17.4 s to 18.8 s (3 runs) |

ConPTY delivered about 78 bytes per read. Painting is not included (hidden
window). A bundled, newer ConPTY is the obvious thing to try; not tested.

## berth
| What | Value |
| --- | --- |
| Full GDI frame, 127x30, mostly empty | 2.4 ms |
| Full GDI frame, 127x30, full of colored text | 6.0 ms |
| Idle CPU, one pane, 5 s sample | 0% |
| Working set, one pane | 15 MB |
| Peak working set, after the 20 MB flood | 22 MB |

The frame numbers are `bench 200` in a script: whole window redrawn each time.

## Not measured
Key-to-pixel latency, comparison with Windows Terminal, GPU use, cold start,
frame-time p99 during a visible flood.
