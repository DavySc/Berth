# Notes: decisions, surprises, and what is untested

## Decisions
- **D3D11 renderer, GDI rasterizer.** Each glyph is drawn once by GDI into an
  atlas; a frame is one instanced draw. Text looks as it did in the first GDI
  version (compared side by side, dark and light). DirectWrite's headers are C++
  only and the project is C. The cost: no ligatures, no color emoji.
- **Compared with Ghostty**, which was the bar set for performance: same idea
  (GPU atlas, instancing, vsync), but berth draws on the UI thread instead of a
  render thread, and rebuilds every row instead of only changed ones. At 1 ms of
  CPU for 16,000 cells neither seemed worth the complexity. Ghostty has no
  native Windows build, so there is no side-by-side number.
- The main loop draws only when the swap chain's frame latency object says it can
  take a frame, so at most one is queued. The frame is built as soon as there is
  room, not just before the next refresh: output that arrives right after waits
  for the following frame.
- **Scope**: the handoff's FIRST-PROMPT asked to stop after M0. The request was a
  prototype for discovering preferences, so this goes further on the visible parts
  (M1 input, M3 taste, M4 status) and left the invisible ones (M2, M5) out. The
  session half of M5 was added later, on request.
- One lock per terminal. Input and terminal replies go through queues so nothing
  blocks on a pty or on the other process.

## Look
- The brief was "less flat", looking at Linear, Tiimo and Ghostty. Taken from
  Linear: depth from a few surface shades, a soft pill for the selected item and
  no accent bars, shortcuts as key caps, the optional card around the content.
  From Tiimo: rounder shapes and a colored number badge. Ghostty draws its tabs
  with the platform's own toolkit (libadwaita, AppKit); there is none to borrow in
  plain Win32, so only the habit of showing close buttons on hover came over. Only
  the websites were looked at, none of the three apps was run.
- The bars keep the terminal's color; depth comes from the shapes on them.
- Rounded shapes and shadows are one more case in the cell shader, computed from
  the distance to the box. No new draw calls, textures or instance fields.

- **Lines**: a line ends on another line or on the window's edge. Split dividers
  therefore run on through the status bar, which has no line of its own, and out
  to the card's outline. Status text moves aside for them.
- All 128 box-drawing characters are drawn by berth (`box_drawing = builtin`), not
  by the font, so they join at any line height. Powerline symbols still come from
  the font and may not fill a tall cell.

## Sessions (host and window)
- **The same exe twice.** `berth.exe --host` has no window and owns each ConPTY,
  its job and the real terminal. A window keeps a copy of each terminal: a
  libghostty snapshot on attach, then the same output bytes. Rendering, selection
  and key encoding did not change.
- **Only the host answers queries**, so replies work with no window and are never
  sent twice.
- **One host per window** (sessions 1 to 8) instead of the handoff's one per user.
  A second window needed no sharing rules, and a crash takes one window's
  programs, not all. If you want tabs moved between windows, one host is better.
- **Framing from PROTOCOL.md, but binary messages instead of JSON**: both ends are
  one program, so there is no JSON parser to write and fuzz.
- The pipe carries keystrokes into your shells: DACL for your account only,
  remote clients rejected, the window checks the pipe's owner and allows the
  server identification only. An elevated berth uses its own names with a high
  integrity label.
- A window that reads slowly slows its programs, as any terminal does; one that
  stops reading for 10 s is disconnected and the programs carry on.
- **A window never resizes its copy by itself.** It asks the host, and does it
  when the answer arrives, between the same two bytes of output as the host did.
  It asks for one size at a time per pane, so a drag cannot pile up work
  (`mirror.h`).
- **Closing and reopening at once finds your session.** A window that knocks
  while the host has not yet heard the previous one leave is answered when it
  has, if that process is gone.
- Bump `WIRE_PROTOCOL` when a message changes or libghostty-vt is updated (the
  snapshot format has its own version). It is 2. A host started by a build with
  protocol 1 is left alone: a new window uses another session and says so.
  `berth.exe --kill` ends it; the old exe can still attach to it.

- **The host is a state machine** (`session.c`, no Windows) behind a thin shell
  (`host.c`): every thread only puts events into one inbox, and one thread hands
  them to the session. So any ordering can be replayed in a test.
- **`tests/sim.c` is that test.** A seed picks what happens next among windows,
  pipe and programs, with real terminals on both sides. Four things must hold:
  a window shows only states the host has been in; with nothing in flight they
  agree; a window opened after the last one is gone gets the session; a pane
  ends at the size last asked for. A failure prints its seed, and
  `sim.exe 1 SEED -v` replays it. It was checked by putting bugs back one at a
  time: it caught seven of eight. The eighth, output sent for a pane the window
  does not have yet, is ignored by the window and so changes nothing to see.

## Surprises (things to remember when you write it yourself)
- libghostty-vt keeps only 10 kB of scrollback unless you raise the limit.
- A ConPTY output pipe does not close when the shell exits. Wait on the process
  handle instead. The handoff skeleton relied on the pipe.
- "Ignore Ctrl+C" is inherited from the parent process. Without
  `SetConsoleCtrlHandler(NULL, FALSE)`, Ctrl+C did nothing when berth was started
  from an automation tool.
- OSC 7501 passes through the in-box ConPTY on Windows 10.0.26100.
- The in-box ConPTY was the throughput bottleneck. Shipping `conpty.dll` and
  `OpenConsole.exe` (`vendor/conpty`) made output 4 to 10 times faster here
  (MEASUREMENTS.md). The brief asked for this in M2 and the first build left it out.
- With the bundled one, more reaches the terminal: berth now answers DA1 itself,
  answers the background color query, and sees Kitty graphics (APC) queries.
  libghostty-vt would answer "supported" to those, so image storage is set to 0.
- The bundled files are loaded by full path from the exe's folder only. Without
  them berth silently uses the ConPTY in Windows.
- "100000 lines" of scrollback stops near 72,000 lines at 107 columns: the 64 MB
  cap comes first.
- Not tried with the bundled ConPTY: WSL, full-screen programs such as vim being
  resized, Windows versions other than 26100.
- Open: 0.5 s stalls of the whole Windows compositor, seen with nobody at the
  machine. Run `check-screen.bat` with the screen on (MEASUREMENTS.md).
- `OpenInputDesktop` succeeding does not mean somebody can see the screen; check
  the time since the last input as well.
- A snapshot taken inside an escape sequence needs
  `CONTINUATION_MAX_BYTES` set before the bytes are written.
- Output keeps arriving while an attach is still sending other panes. The first
  version dropped it; a flood test with reattaches found 20 missing lines.
- A synchronous pipe handle cannot read and write at once (reads block writes):
  the link uses overlapped I/O.
- A running exe cannot be overwritten but can be renamed; `build.bat` does that,
  or every rebuild would mean killing your sessions.
- The handoff's `skeleton/` and prebuilt exes were not run. berth was written
  fresh; the vendored `ghostty-vt.dll` is the one from the handoff.

## Tested on this machine (scripted, `berth.exe --script file`)
PowerShell 5.1 and cmd, typing, history and line editing, Ctrl+C, scrollback and
wheel, window resize, tabs, splits, zoom, presets, leader keys, flip and save,
settings hot reload, OSC 7501 with the demo agent, drag selection highlight,
nonzero exit code, closing panes during a flood. One real-window run with posted
key messages. Unit tests, MSVC `/analyze`, AddressSanitizer (berth's code, not
the DLL), 60 s of fuzzing on the settings parser.

Renderer: atlas overflow, a title change on every line of a flood, device loss
(simulated with the `devicelost` command), with `/analyze` and ASan.

Sessions: reattach with tabs, splits, window size; alternate screen (identical
pixels), agent status that changed while no window existed, programs exiting while
detached, 69k lines of scrollback, 30k numbered lines with windows attaching and
leaving (none lost or repeated), two windows at once, `--kill`, rebuild with a
live session, host killed under a window, junk on the pipe, pipe permissions, an
incompatible old host, a command that does not start. `/analyze`, ASan on host and
window, 90 s of fuzzing on the message and layout parsers.

Look: scripted screenshots of all three tab positions, `soft` and `flat`, the
card, a dark and a light theme, the shaded bars, a 420x300 window; scripted hover
and clicks on the close button, "New tab" and the settings hint; `/analyze`, ASan.

Lines: `python -I tests\check_lines.py` reads screenshots back and checks that
split dividers end on something (every tab position, card, status bar, both
styles) and that box characters reach their cell edges (four line height, spacing
and size combinations); also under ASan. Not covered by it: joins inside a
character (looked at once, magnified), display scaling above 100%.

## Conformance tables
`tests/conformance/*.txt`: 142 cases, run by `tests\test_conformance.exe` in the
unit stage (release and ASan), stating what a terminal does with a byte stream:
cursor and movement, erase/insert/delete and margins, SGR flags and colours,
the modes that change behaviour (including the alternate screen pairings),
OSC 0/2/7/8/9;4/133, the character sets and DECALN, multi-byte and wide
characters, and the query answers (DA, DSR, DECRQM, XTVERSION). A `split` case
also runs its feed cut at every byte boundary. The reader (`src/conformance.c`)
is a pure module with its own fuzzer; the corpus is the tables themselves.

The cases are normative (xterm, DEC's manuals and ECMA-48 as the reference).
Where libghostty-vt 1.0.3 differs, the case says `known-divergence` and is
reported, not failed; three now:

- a wrap stays pending even with DECAWM off; xterm sets none (`modes.txt`)
- OSC 9;4 in the Windows shorthand (`ESC ] 9;4;50`) is not read, and does not
  remove on the bare form either: the state is wanted, `ESC ] 9;4;1;50` and
  `ESC ] 9;4;0` (`osc.txt`). berth's own OSC 9;4 (the taskbar progress) is fed
  by real programs in the Windows form, so ConPTY or the program may be
  rewriting it; untested with a live shell.

Two of these three were first found as wrong-looking table results and only
believed after a standalone probe reproduced them; the third (wide characters)
a probe *falsely* confirmed, because Git Bash mangled multi-byte arguments on
the way to the probe. The lesson is written here for next time: a probe is
evidence about the probe's input, not about the library, until the input is
verified byte for byte.

Not covered by the tables: keyboard encoding, mouse input, rendering, Kitty
graphics, snapshot fidelity. The DA and XTVERSION answers are berth's
declared identity; another implementation answers its own.

## NOT tested: try these first
- **The look with a real mouse and display**: hover while moving (it was scripted),
  the pointer leaving the window, scaling other than the one the screenshots were
  taken at, how the faint shadows read on your screen
- **Sessions in daily use**: sleep and resume, hours or days detached, a real
  full-screen editor across a reattach (only a scripted imitation was)
- Sessions when elevated, with another user signed in, or started from a tool that
  puts berth in a job that forbids breaking away (the host would die with it)
- A window that hangs (the 10 s disconnect), the confirm dialog with
  `on_close = end-programs`, restoring a maximized window or a missing monitor
- **Anything that needs a lit screen.** The session was locked while the D3D11
  renderer was built; pictures were read back from the GPU. Run
  `check-screen.bat` for frame pacing, latency and transparency. Transparency
  with a flip-model swap chain is the part most likely to be wrong.
- Resizing by dragging the border, other GPUs, remote desktop, the software
  (WARP) fallback, a real driver reset
- Copy and paste, copy on select, the paste warning (tests left your clipboard alone)
- Real modifier chords from a physical keyboard, **dead keys and AltGr**
  (US-International), IME input
- Full-screen programs (vim, less, lazygit), mouse reporting, Kitty keyboard
- WSL, PowerShell 7 (not installed here)
- Nushell (`shell = nu`): only the not-installed fallback has been run; nu itself,
  and whether it reports its folder for new tabs (OSC 7), are untested
- Moving between monitors with different DPI
- Middle-click links, taskbar flashing, bell, close confirmation
- Whether Claude Code or Codex actually send OSC 7501

## Starting in a folder, dropped files, tab names
- `-d` and `--` add a tab beside whatever is still running instead of starting a
  second session, so a shortcut never strands your programs. The command gets the
  session host's environment, like every other pane.
- A dropped path is typed for a shell berth cannot see, so the quoting has to be
  safe in cmd and PowerShell at once. A name with both something PowerShell
  expands and something cmd obeys is refused. WSL panes get the Windows path.
- Tab names live in the saved layout, so they last as long as the session.

Run in scripted windows. **Not tested:** a real drag from Explorer or FilePilot
(the script sends the same message a drop does), a double click with a real mouse.

## Search, copy mode, current folder, plain links

Decisions worth knowing before writing your own:

- libghostty-vt does the searching. Which match is current is tracked by berth:
  the library's own selection (1.0.3) jumps to the newest match when the selected
  one scrolls off the screen into history. Seen while output was arriving.
- `ghostty_search_feed` costs time in proportion to the number of hits, so it is
  only called after output, scrolling or resizing.
- A folder reported by a program is untrusted. Only an existing folder on a drive
  letter is used; network paths are refused, since opening one signs in to the
  server it names. A program (or a file you print) can still choose which local
  folder your next tab opens in, as in Windows Terminal. cmd looks in the current
  folder first when you run something, so glance at the prompt.
- Copy mode writes to the window's terminal selection, so drawing and copying are
  the same code as for the mouse.

Run on this machine, hidden scripted windows, release and AddressSanitizer builds:
search counts and positions (also during output), copy mode (words, lines, block,
wide characters, jumping to a hit), folders in cmd and PowerShell, after reopening
the window and against the previous build's host, `$?` in a wrapped prompt, plain,
bracketed, wrapped and OSC 8 links, `/analyze`, 90 s of fuzzing on `src/text.c`.

**Not tested:** anything with a real keyboard or mouse, the hand cursor over a
link, whether a middle click actually opens your browser (scripted runs only record
the address), writing to the real clipboard from copy mode (the screen was locked,
which blocks it), PowerShell 7, a custom prompt such as oh-my-posh or Starship,
WSL.

Also fixed: since the switch to the newer ConPTY, PowerShell tabs were labelled
"shell". A pane is now named after its program until the program names itself.

## Hardening after code review
Three reviews, each of one part of the code, then fixes and a way to keep them
fixed.

`build.bat check` runs everything: the vendored binaries against
`vendor/SHA256SUMS`, unit tests (release and ASan), `/analyze`, the three
fuzzers over `tests/corpus` (a fixed seed and number of inputs, so a failure
repeats), `tests/ui/*.txt` (release and ASan, with the sanitizer's reports from
window and host collected from files), the pixel check and the session tests.
Last full run on this machine: all passed.

Fixed, each with a script in `tests/ui` that failed before the fix: mouse motion
reported for every pixel instead of every cell; no focus reports (mode 1004); a
selection drag carried across a switch to the alternate screen; the wheel
ignoring mode 1007; characters beyond U+FFFF skipping the font and the glyph
cache rebuilding every frame when its atlas was full. That last fix covers the
atlas area only. The lookup table has 16,384 slots and counts as full at 12,288
(glyph.c SLOTS), and growing the atlas does not make room in it: a screen with
more distinct glyphs than that still rebuilds, twice or more, every frame. Known,
not fixed, and not covered by a script.

Fixed, shown by making the failure happen with temporary code: the session host
crashing when a pane could not be set up, and ending every program when the next
pipe instance could not be created.

Fixed from reading the code, **not exercised by any test**: use of a closed pane
after the paste warning; no repaint while a message box is open or the title bar
is held; an unfocused cursor blinking; releases of keys berth kept for itself
reaching Kitty-keyboard programs; mouse buttons left down after Alt+Tab; the
throttle on a slow window judging by queue size instead of progress; a program
surviving its pane when it cannot be put in a job; a search match kept across a
screen switch; dragging a divider while tabs change; AltGr and surrogate pairs in
the palette; a settings file over 16 KiB being cut silently.

Invariants are written at the top of the modules that have them and checked by
`ASSERT` (`src/check.h`), which stays in release builds: lock ownership, queue
bounds, the split tree (`layout_check`), atlas bounds.

Fixed, found by the simulator (it had been listed as suspected): changing the
cursor setting wrote `ESC[0 q` into the terminal even in the middle of a
program's sequence, cutting it in half so the rest printed as text. It is now
only written between sequences.

Fixed by protocol 2:
- Resizing during output left the window's copy unlike the host's, so reopening
  changed what you saw. Reproduced in 3 of 3 runs before, none after; now a test
  (`tests/sessions.py resize`).
- A new window could be told a session was taken while the host was still
  reading the closed window's connection. Found with a model
  (`design/attach_model.py`) and the simulator; never reproduced with the real
  program, so the fix is tested only in the simulator.
- The start folder travelled as a side channel of the settings message, and pane
  state crossed the pipe as raw struct memory, with whatever the stack held
  behind a status id.

Found in review and **not fixed**:
- Suspected, not reproduced: a low-integrity program creating the pipe name first
  could deny a session.
- Under synchronized output (mode 2026) highlights can be drawn over an older
  picture, and a program that never ends it is released by a 100 ms timer.
- A snapshot that fails to encode or decode, and input dropped on a full pty
  queue, are not reported.
- Performance: per-chunk allocations, a 100 ms wakeup while idle, per-cell lookups
  when reading a row.
- Missing: the IME window follows nothing; parts of the Kitty keyboard protocol.

## Drawing in three steps
`render.c` reads the panes into a `FrameInput`, locking each once; `frame.c` turns
that into rectangles and changes nothing; `gpu.c` presents them. What drawing used
to change on the way (the view following the copy cursor, the settings panel's
scroll position) is now an update that runs before the snapshot is taken.
Checked by screenshots of 29 states, byte for byte the same as the build before,
and by `tests/test_frame.c`, which draws without a window.

## Decisions apart from doing
Keys, copy mode, search, the mouse and links are pure modules: they take a
terminal and an input, move the terminal's cursor, view or selection, and *return*
anything that reaches outside it (copy, open, close, redraw). `modes.c`,
`input.c` and `mouse.c` do those. Three things this made visible:

- A key goes to at most one of: nobody, the palette, a shortcut, a mode, the
  program. `keymap_route` is that sentence as code; before, it was spread over
  early returns in `input_key`.
- Only `search_tick`, the bulk of the matching, runs without the pane lock, and
  `search.h` says which calls need it.
- Which links are refused is now asked directly (`file:`, `javascript:`, a
  network share and others in `tests/test_modes.c`); the scripts only ever
  clicked good ones.

`tests/test_modes.c` takes about half a second; the UI scripts it overlaps with
are kept, as the only check of the window's side. Not covered by either: which
messages `mouse.c` sends for a divider drag or a click on a tab.

## Decisions about what comes next
Made by the project's owner on 9 December 2026. None of this is built yet.

- **Target: Tier 1.**
- **OSC 7577 (signed resume) stays**, and is held to the standard of everything
  else that reads bytes a program chose: its signature and trust checks are not
  weakened for convenience, and it gets a fuzz target and tests.
- **IME through IMM32**: `WM_IME_STARTCOMPOSITION`, `WM_IME_COMPOSITION`,
  `WM_IME_ENDCOMPOSITION` and `ImmSetCompositionWindow`. TSF is deferred and not
  part of the plan. Expected limitation: voice typing and handwriting may work
  only in part. Today a finished IME result arrives as characters, and nothing is
  drawn while composing.
- **UI Automation is out of scope**, so there is no screen reader support. To
  leave the door open, what is on the screen should stay cheap to copy as a
  snapshot under the pane lock, as `read_visible` does for drawing.
- The repository is to become public, for free hosted CI, after an audit; the
  owner changes that setting.

## Known limits
- Sessions end at sign-out or reboot; nothing is saved to disk. Resume after a
  restart (OSC 7577) is not built.
- Selection and the open palette are not restored. Bells and clipboard writes that
  happen with no window are dropped.
- **A reopened window can differ from the host after a resize**, in one corner:
  libghostty-vt 1.0.3 does not carry all of a terminal in a snapshot. Seen with a
  wrapped line reaching into the scrollback whose next row was erased, with the
  cursor elsewhere: restored it looks the same, but widening joins the line
  differently. Found by the simulator (77 such endings in 100,000 random
  histories made to provoke it); not seen in use, not reported upstream.
- An unfinished escape sequence longer than 1 MiB at attach time gives that pane a
  blank screen until it prints again.
- Scrollback is held twice (host and window).
- Status from OSC 9;4 is shown, but there is no screen-scraping fallback for
  agents that report nothing.
- The current folder is only known for cmd and PowerShell panes berth started with
  `new_dir = current-folder`, and for shells that report it themselves (OSC 7 or
  OSC 9;9). WSL, ssh and `cmd` started inside PowerShell report nothing new.
- Search is plain text, case-insensitive for ASCII only, no regular expressions.
  It searches the window's copy of the scrollback.
- A search with very many hits is slow to update: every look at new output or a
  new scroll position costs 14 ms at 72,000 hits and 40 ms at 216,000.
- A middle click on an address stops at spaces and at box-drawing characters, so an
  address that a full-screen program broke over two lines itself opens only in part.
- A preset overwrites unsaved settings (font and shell are kept).

## Changes made without running them (9 December 2026)

A review found the items below; they were fixed from a machine that cannot run
Windows programs. Each compiles (`tools/zigcheck.sh`, clang through zig, compile
only) and none has been run. Run `build.bat check` before trusting any of them.

- `search.c` used `static_assert` without `<assert.h>`: it built only under MSVC.
  Seen failing under clang, then compiling.
- `link_listen` returned `INVALID_HANDLE_VALUE` on one failure path and NULL on the
  rest, and callers test for NULL, so the host's accept loop would retry a dead
  handle every millisecond. Now NULL everywhere, and the accept loop backs off for
  250 ms on `ERROR_INVALID_HANDLE`. New `tests/test_link.c` (built with
  `BERTH_TESTING`, last unit stage in `build.bat`) has not been run, so it has not
  been seen failing first.
- `new_pane` now refuses an id below `next_id`, as `session.h` says it must. No
  test yet: the simulator never reuses an id, so it does not exercise this, and it
  has not been re-run with the change.
- Documents: the glyph-cache entry above, `settings.h`'s thread note and
  `COMPARISON.md` were stating more than the code or the measurements support.

