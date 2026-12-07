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
- The main loop waits on the swap chain's frame latency object, so a frame is
  built as late as possible and at most one is queued.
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
- Bump `WIRE_PROTOCOL` when a message changes or libghostty-vt is updated (the
  snapshot format has its own version).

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
- Moving between monitors with different DPI
- Ctrl+click links, taskbar flashing, bell, close confirmation
- Whether Claude Code or Codex actually send OSC 7501

## Known limits
- Sessions end at sign-out or reboot; nothing is saved to disk. Resume after a
  restart (OSC 7577) is not built.
- Selection and the open palette are not restored. Bells and clipboard writes that
  happen with no window are dropped.
- Resizing is applied to the window's copy at once and to the host's a moment
  later; if they ever wrapped differently, reopening shows the host's version.
- An unfinished escape sequence longer than 1 MiB at attach time gives that pane a
  blank screen until it prints again.
- Scrollback is held twice (host and window).
- Status from OSC 9;4 is shown, but there is no screen-scraping fallback for
  agents that report nothing.
- New tabs and splits start in your home folder, not the current pane's folder.
- A preset overwrites unsaved settings (font and shell are kept).
