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

## Frame cost of the rounded look
`bench 500`, hidden window, one cmd pane showing a directory listing, 107 columns,
before and after the change on the same day. D3D11 total, including the GPU.

| View | Flat only (before) | `soft` (default) |
| --- | --- | --- |
| Terminal | 1.02 to 1.11 ms | 1.04 to 1.15 ms |
| Settings panel open | 1.24 to 1.26 ms | 1.30 to 1.31 ms |
| CPU p50, terminal | 0.10 to 0.12 ms | 0.10 to 0.11 ms |

First batch of each run left out (warm-up). The absolute numbers are higher than
in the table above, which was taken in another session; compare within a table.
The `soft` grid has one row less because its tab bar is taller.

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

**What these latency numbers cannot see:** the clock stops at the first frame
presented after the *first* chunk of output. If an echo arrives in two chunks and
the second misses that frame, the delay is not counted. Not yet re-measured with
a test that waits for the echoed character itself.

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

ConPTY delivered about 78 bytes per read. The next section is what a newer one
changed.

## Bundled ConPTY 1.25.261109001 against the one in Windows
The same berth build with `conpty = bundled` and `conpty = system`, runs
alternated, visible window. **Nobody was at the machine; the screen was most
likely locked or off.**

| What (median of 3 runs) | In Windows | Bundled |
| --- | --- | --- |
| Output, plain text, 40 MB | 11.1 MB/s | 108.5 MB/s |
| Output, colored text, 30 MB | 7.0 MB/s | 38.1 MB/s |
| Output, box, CJK and symbols, 15 MB | 12.6 MB/s | 53.7 MB/s |
| Key to present, cmd, median of 100 keys | 0.97 to 1.03 ms | 1.14 to 1.21 ms |
| Same, 90th percentile | 12.8 to 15.5 ms | 15.6 to 20.7 ms |
| Idle memory, one pane (working set / private) | 86 / 76 MB | 89 / 76 MB |
| After 40,000 lines | 107 / 94 MB | 111 / 95 MB |

Windows Terminal in the same batch: 95.2, 30.8 and 44.5 MB/s (at 133x33; berth
at 120x29).

Launch until a command typed at the first prompt has run (10 launches each, a
scratch build without the script's start delay): cmd median 0.78 to 0.81 s in
Windows, 0.27 to 0.56 s bundled; PowerShell 1.12 and 1.05 s. All of these jump
between about 0.25 and 1.1 s from run to run (cmd) with either host, so the
medians do not show a difference.

## Half-second stalls: open, needs a check with the screen on
In the latency script a few keys in every hundred take 0.5 or 1.0 s. Traced, in a
scratch build with timers:

- The echo is back within 1 ms. The time goes into `OMSetRenderTargets`, the first
  call of a frame that touches the back buffer (about 515 ms), or into waiting for
  the swap chain to be ready.
- It does not change with the ConPTY, 2 or 3 buffers, flip-sequential, sync
  interval 0, no waitable object, the Intel or NVIDIA chip, or software rendering.
- It happens **without berth**: timing `DwmFlush` from a separate program, the
  compositor stalled 46 times in 120 s, 0.50 to 0.52 s each.
- The NVIDIA chip stayed powered (D0) throughout. No program's CPU use stood out.

**All of this was taken with nobody at the machine (no input for hours, no window
in front), so it may only happen while the screen is locked or off.** To find out,
run `check-screen.bat` with the screen on.

## Sessions: before and after moving the programs into a host process
Screen locked, same caveat as above. "Before" is the build right before the host.

| What | Before | After |
| --- | --- | --- |
| Key to present, cmd, median of 200 (3 runs) | 0.54 to 0.59 ms | 0.61 to 0.64 ms |
| Same, 90th percentile | 0.84 to 1.31 ms | 0.98 to 1.02 ms |
| Same, worst key | 3 to 13 ms | 11 to 27 ms |
| 8.7 MB written by a program, median of 3 | 9.8 MB/s | 9.8 MB/s |
| Open, wait 0.8 s, close (hidden window) | 1.25 s | 1.29 s |
| Idle memory, one pane (working set / private) | 40 / 69 MB | window 40 / 69, plus host 10 / 5 MB |

With 69,000 lines of scrollback: window 103 / 132 MB, host 74 / 67 MB. Reattaching
to it took about 0.2 s longer than opening a fresh window. Over 10 idle seconds
the window used 31 ms of CPU and the host 16 ms; the host alone used none.

The worse maximum latency is one key in 200 and was not investigated.

## Searching a full scrollback
72,056 lines (the 64 MB cap), 107 columns, release build, screen locked. "Search"
is from the needle to the end, in slices on the UI thread; "step" is one jump to
the next match afterwards.

| Needle | Hits | Search | Longest slice | Step |
| --- | --- | --- | --- | --- |
| a line that occurs once | 1 | 81 to 113 ms | 4 ms | 0.2 ms |
| text that is absent | 0 | 79 to 85 ms | 4 ms | 0.3 ms |
| a word on every line | 72,052 | 139 to 163 ms | 14 to 31 ms | 14 ms |
| the letter e | 216,161 | 212 to 242 ms | 42 to 44 ms | 0.6 ms |

The longest slices and the 14 ms step are inside the library's `feed`. Key-to-present
latency was not re-measured after these features.

## Resizing, now that the host decides when
Release build, screen locked, hidden window.
From asking for a size to the window's copy having it (two reflows and a round
trip; before protocol 2 the window reflowed at once, which was not timed):

| Scrollback in the pane | median | 95th percentile | worst of 61 |
| --- | --- | --- | --- |
| empty | 0.65 ms | 0.96 ms | 27 ms |
| 100,000 lines | 11.8 ms | 16.7 ms | 28 ms |

A drag with four tabs of 100,000 lines each (the window moved with
`SetWindowPos`), time from the last size to the text settling:

| Drag | one size at a time (as built) | every size sent |
| --- | --- | --- |
| 60 steps a second, 2 s | 61 ms | 2.7 s |
| 144 steps a second, 1.5 s | 95 ms | over 6 s |

## Drawing split into collect, build and present
`bench 500` on both builds in turn: the same fed text (dense, colored, styled),
hidden window. CPU p50 per frame, before / after:

| Grid | One pane | Settings panel open | Split in two |
| --- | --- | --- | --- |
| 107x21, about 3,100 quads | 0.17 / 0.17 ms | 0.20 / 0.21 ms | 0.17 / 0.18 ms |
| 207x44, about 12,900 quads | 0.66 / 0.65 ms | 0.71 / 0.72 ms | 0.67 / 0.68 ms |

No difference beyond run-to-run noise: the snapshot costs one more pass over the
cells, which does not show.

## Tests of keys, search, copy mode, mouse and links
`build\test_modes.exe`, release build, 10 runs including process start: median
451 ms (442 to 477). Most of it is the random part. The seven UI scripts that
cover the same ground each start a window and a shell and wait for it; they were
not timed one by one.

## `main` against `restructure`, before merging
`main` at 2da26d7 and `restructure` at 9c67952, both release builds with the
bundled ConPTY, runs alternated. Visible window of 118x23, a cmd pane.
**The lock screen process was running, so the screen was most likely locked.**

Output: a Python program writes a file in 32 KB writes. "Shown" ends when the
window has the last line on screen (read from the time of a screenshot taken
then; the script looks every 20 ms). Median of 5 runs, range in brackets.

| Shown, MB/s | `main` | `restructure` |
| --- | --- | --- |
| Plain text, 150 MB | 132.7 (128.7 to 133.8) | 129.6 (127.5 to 130.5) |
| Colored text, 60 MB | 34.4 (34.0 to 34.8) | 33.9 (33.7 to 34.3) |
| Box, CJK and symbols, 90 MB | 84.4 (83.4 to 85.0) | 83.2 (81.4 to 84.7) |

So `restructure` is 1 to 2% slower at taking output.

Key to present, 200 keys a run, 3 runs each. In the flood rows a second pane,
split beside the one being typed in, prints colored lines without stopping.

| ms | `main` | `restructure` |
| --- | --- | --- |
| Quiet: median | 1.10 to 1.13 | 1.05 to 1.09 |
| Quiet: 90th percentile | 16.2 to 17.5 | 15.9 to 17.3 |
| Quiet: worst | 529 to 530 | 516 to 527 |
| Flood beside it: median | 2.76 to 2.77 | 2.78 to 2.80 |
| Flood beside it: 90th percentile | 2.93 to 2.97 | 2.91 to 2.93 |
| Flood beside it: worst | 5.5 to 5.6 | 5.5 to 5.8 |
| Flood's own rate meanwhile, MB/s | 71.9 to 72.3 | 70.5 to 71.0 |

No difference in key latency. One thread parsing every pane in the host costs
nothing measurable here. The half-second worst cases are the stalls described
above; they are in both.

The latency clock stops at the first frame after the next output of the focused
pane. These numbers are not comparable with the output rates in the ConPTY
section above, which used another program to produce the output.

## Folders and commands on the command line, file drop, tab names
89e4d30 against 960dffe, release builds in sibling folders, runs alternated,
screen most likely locked. Method as in the section above.

| | Before | After |
| --- | --- | --- |
| berth.exe, bytes | 349,696 | 354,816 |
| Idle window, working set / private, MB | 65.6 / 68.9 | 65.6 / 69.0 |
| Idle host, MB | 10.4 / 5.7 | 10.4 / 5.8 |
| After 100,000 lines: window, MB | 76.3 / 78.1 | 76.4 / 78.1 |
| After 100,000 lines: host, MB | 20.0 / 13.7 | 20.0 / 13.8 |
| To the first prompt, hidden window, ms: median of the fast runs | 395 | 398 |
| Runs of 40 that were fast (the rest take about 0.8 s or more, in both) | 24 | 21 |
| Output shown, plain / colored / box and CJK, MB/s | 127.6 / 33.7 / 82.5 | 127.7 / 34.3 / 82.0 |
| Key to present, median, quiet, ms | 1.04 to 1.12 | 1.05 to 1.11 |
| Same beside a flooding pane | 2.77 to 2.78 | 2.77 to 2.80 |

Memory is the median of 3 runs, output of 5. A build run from the temporary
folder and one run from the project folder differed twofold in startup medians
only because of the bimodal times, so compare startup with many runs.

## Not measured
Ghostty itself (no native Windows build), true key-to-pixel
latency, GPU load and power draw.
