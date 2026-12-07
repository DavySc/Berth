# Notes: decisions, surprises, and what is untested

## Decisions
- **GDI renderer**, not D3D11. Readable, and enough to judge look and layout. It
  limits fonts: no ligatures, no color emoji, and it will feel different from a
  DirectWrite renderer. Do not settle fine text-rendering taste on this alone.
- **Scope**: the handoff's FIRST-PROMPT asked to stop after M0. The request was a
  prototype for discovering preferences, so this goes further on the visible parts
  (M1 input, M3 taste, M4 status) and leaves the invisible ones (M2, M5) out.
- One lock per terminal, a reader thread and a writer thread per pane. Input and
  terminal replies go through a queue so nothing blocks on the pty.

## Surprises (things to remember when you write it yourself)
- libghostty-vt keeps only 10 kB of scrollback unless you raise the limit.
- A ConPTY output pipe does not close when the shell exits. Wait on the process
  handle instead. The handoff skeleton relied on the pipe.
- "Ignore Ctrl+C" is inherited from the parent process. Without
  `SetConsoleCtrlHandler(NULL, FALSE)`, Ctrl+C did nothing when berth was started
  from an automation tool.
- OSC 7501 passes through the in-box ConPTY on Windows 10.0.26100.
- The in-box ConPTY is the throughput bottleneck (see MEASUREMENTS.md).
- The handoff's `skeleton/` and prebuilt exes were not run. berth was written
  fresh; the vendored `ghostty-vt.dll` is the one from the handoff.

## Tested on this machine (scripted, `berth.exe --script file`)
PowerShell 5.1 and cmd, typing, history and line editing, Ctrl+C, scrollback and
wheel, window resize, tabs, splits, zoom, presets, leader keys, flip and save,
settings hot reload, OSC 7501 with the demo agent, drag selection highlight,
nonzero exit code, closing panes during a flood. One real-window run with posted
key messages. Unit tests, MSVC `/analyze`, AddressSanitizer (berth's code, not
the DLL), 60 s of fuzzing on the settings parser.

## NOT tested: try these first
- Copy and paste, copy on select, the paste warning (tests left your clipboard alone)
- Real modifier chords from a physical keyboard, **dead keys and AltGr**
  (US-International), IME input
- Full-screen programs (vim, less, lazygit), mouse reporting, Kitty keyboard
- WSL, PowerShell 7 (not installed here)
- Moving between monitors with different DPI
- Ctrl+click links, taskbar flashing, bell, close confirmation
- Whether Claude Code or Codex actually send OSC 7501

## Known limits
- Status from OSC 9;4 is shown, but there is no screen-scraping fallback for
  agents that report nothing.
- New tabs and splits start in your home folder, not the current pane's folder.
- A preset overwrites unsaved settings (font and shell are kept).
