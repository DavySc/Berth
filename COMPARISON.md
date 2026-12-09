# berth against Ghostty, WezTerm and Windows Terminal

> **Anecdote, not a benchmark.** One machine, a few runs, medians only, no spread.
> The screen was locked or off during the output runs, the grids differ between
> the terminals, and the WezTerm numbers are from an earlier batch. Do not read a
> ranking from this page; MEASUREMENTS.md says how the berth numbers were taken.

7 December 2026. Windows Terminal 1.24.12741.0 (installed, your settings), WezTerm
20240203-110809-5046fc22 (latest stable, portable, default settings, deleted
afterwards), berth with its bundled ConPTY 1.25. Machine as in MEASUREMENTS.md.

## Measured

| | berth | Windows Terminal | WezTerm |
| --- | --- | --- | --- |
| Output, plain text (MB/s) | 109 | 95 | 8.5 |
| Output, colored text (MB/s) | 38 | 31 | 6.4 |
| Output, box, CJK and symbols (MB/s) | 54 | 33 to 45 | 10.0 |
| Memory, one idle shell: working set / private (MB) | 89 / 76 | 134 / 74 | 160 / 54 |
| Same after 40,000 lines (MB) | 111 / 95 | 143 / 83 | 175 / 68 |
| CPU in 10 idle seconds (ms) | 0 to 16 | 16 to 78 | 0 to 16 |
| Launch until the shell process exists, median per batch (ms) | 180 to 600 | 450 to 830 | 230 to 260 |

How:
- **Output**: a Python program inside each terminal writes 40, 30 and 15 MB and
  times its own writes; median of 3 runs. Grids: berth 120x29, WezTerm 120x30,
  Windows Terminal 133x33 (it ignored the requested size). WezTerm is from an
  earlier batch the same day. The screen was locked or off for all of it.
- **Memory**: all processes of the terminal, including berth's session host and
  the console host; not the shell. Windows' CPU time has 16 ms steps. Windows
  Terminal and WezTerm are from the earlier batch.
- **Startup**: batches of seven launches, first of each left out. berth and
  Windows Terminal are bimodal (berth 0.12 or 0.6 s, with outliers to 1.4 s;
  Windows Terminal to 2.7 s); the cause was not looked into. It says when the shell
  was started, not when the first picture appeared.

Not measured: key-to-screen latency (berth's own number has no counterpart in the
others), frame pacing.

### What made the difference to output
At first berth used the ConPTY built into Windows and managed 10, 7 and 12 MB/s,
whatever its renderer did. Shipping Microsoft's current ConPTY (`vendor/conpty`)
is the whole change. `conpty = system` brings the old behavior back.

## Features

Checked on 7 December 2026 against Ghostty 1.4.0, WezTerm 20240203 (latest
stable; "nightly" where it differs) and Windows Terminal 1.25 (stable; you have
1.24, which is also what was measured above). berth's column is from its code;
several of its entries have not been tried by hand (NOTES.md). The others are from
their documentation, not from running them. † is from general knowledge, with no
page found that says it. Ghostty has no official Windows build: it is macOS and
Linux only.

| | berth | Ghostty | WezTerm | Windows Terminal |
| --- | --- | --- | --- | --- |
| Runs on Windows | yes | **no** | yes | yes |
| Tabs and splits | yes | yes | yes | yes |
| Rename / reorder tabs | **no** | yes (keys) | yes (keys, CLI) | yes |
| Programs survive closing the window | yes, by default | no | with a multiplexer set up; not documented for native Windows | no, layout only |
| Scrollback search | yes, plain text | yes | yes | yes |
| Keyboard copy mode | yes | not built in | yes | yes |
| Ligatures, color emoji | **no** | yes | yes | yes † |
| IME | result only, no inline preview | yes | yes | yes |
| Images | **no** | Kitty | Kitty, Sixel, iTerm2 | Sixel |
| Kitty keyboard protocol | implemented, untested through ConPTY | yes | yes | yes |
| Clickable links | OSC 8 and plain URLs | OSC 8 and plain URLs | OSC 8 and plain URLs † | yes |
| New tab in the same folder | yes: cmd and PowerShell, not WSL | yes | yes, with shell setup | by duplicating the tab, with shell setup |
| Jump between prompts | **no** | yes | yes | yes, with shell setup |
| Progress bar (OSC 9;4) | yes | yes | nightly | yes |
| Agent status (OSC 7501) | **yes** | parsed, not shown | not found | not found |
| Desktop notifications | taskbar flash only | yes | partial | preview 1.26 |
| Drop-down terminal on a global key | **no** | yes | not found | yes |
| Command palette | yes | yes | yes | yes |
| Settings | live palette, text file | text file | Lua | window and JSON |
| Color themes | 9 | hundreds | hundreds † | a handful, plus your own |
| Transparency | whole window, untested | background, blur on some systems | background, acrylic | background, acrylic |
| Custom shaders | **no** | yes | not found | experimental |
| SSH help | no | yes | built-in client | profiles from your SSH config |
| Scripting from outside | **no** | limited | CLI and Lua | `wt` command line |
| Shell profiles | four fixed shells | one command | launch menu | yes |
| Screen reader | **no** | macOS, limited | not found | yes † |

## Reading it
- **What you would miss first in berth**: ligatures and color emoji. Search, a
  keyboard copy mode, new tabs in the current folder and clicking plain addresses
  were added after this comparison was first written.
- **Where berth is ahead**: programs survive closing the window with no setup, it
  shows agent status, and every preference can be switched while you look. Output
  speed is the highest measured here.
- **Ghostty** is the closest model for features and shares berth's terminal core,
  but you cannot run it on Windows.
- **To work in today**: Windows Terminal.
- **For your own implementation**: decide early about the ConPTY you ship. It
  matters more for speed than the renderer does.

## Sources
- Ghostty: [features](https://ghostty.org/docs/features),
  [1.4.0 notes](https://ghostty.org/docs/install/release-notes/1-4-0),
  [configuration](https://ghostty.org/docs/config/reference),
  [download](https://ghostty.org/download)
- WezTerm: [features](https://wezterm.org/features.html),
  [changelog](https://wezterm.org/changelog.html),
  [multiplexing](https://wezterm.org/multiplexing.html),
  [shell integration](https://wezterm.org/shell-integration.html)
- Windows Terminal: [releases](https://github.com/microsoft/terminal/releases),
  [actions](https://learn.microsoft.com/en-us/windows/terminal/customize-settings/actions),
  [appearance](https://learn.microsoft.com/en-us/windows/terminal/customize-settings/profile-appearance),
  [shell integration](https://learn.microsoft.com/en-us/windows/terminal/tutorials/shell-integration),
  [progress](https://learn.microsoft.com/en-us/windows/terminal/tutorials/progress-bar-sequences),
  [Sixel](https://devblogs.microsoft.com/commandline/windows-terminal-preview-1-22-release/)
