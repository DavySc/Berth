# berth against Windows Terminal and WezTerm

7 December 2026. Windows Terminal 1.24.12741.0 (installed, your settings), WezTerm
20240203-110809-5046fc22 (latest stable, portable, default settings, deleted
afterwards), berth with its bundled ConPTY 1.25. Machine as in MEASUREMENTS.md.

## Measured

| | berth | Windows Terminal | WezTerm |
| --- | --- | --- | --- |
| Output, plain text (MB/s) | **109** | 95 | 8.5 |
| Output, colored text (MB/s) | **38** | 31 | 6.4 |
| Output, box, CJK and symbols (MB/s) | **54** | 33 to 45 | 10.0 |
| Memory, one idle shell: working set / private (MB) | **89** / 76 | 134 / 74 | 160 / **54** |
| Same after 40,000 lines (MB) | **111** / 95 | 143 / 83 | 175 / **68** |
| CPU in 10 idle seconds (ms) | 0 to 16 | 16 to 78 | 0 to 16 |
| Launch until the shell process exists, median per batch (ms) | 180 to 600 | 450 to 830 | **230 to 260** |

How:
- **Output**: a Python program inside each terminal writes 40, 30 and 15 MB and
  times its own writes; median of 3 runs. Grids: berth 120x29, WezTerm 120x30,
  Windows Terminal 133x33 (it ignored the requested size). WezTerm is from an
  earlier batch the same day, with the screen locked.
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

berth's column is from its code. The other two are from general knowledge of
those programs: **not checked here**, so verify before relying on one.

| | berth | Windows Terminal | WezTerm |
| --- | --- | --- | --- |
| Tabs and splits | yes | yes | yes |
| Programs survive closing the window | yes, by default | no (restores layout) | yes, if its multiplexer is configured |
| Agent status (OSC 7501) | yes | no | no |
| Scrollback search | **no** | yes | yes |
| Keyboard selection (copy mode) | **no** | yes | yes |
| Ligatures, color emoji | **no** | yes | yes |
| Images in the terminal | **no** | Sixel | Sixel, iTerm2, Kitty |
| Shell profiles | four fixed shells | yes | launch menu |
| New tab in the current folder | **no** | with shell setup | with shell setup |
| Rename or reorder tabs | **no** | yes | partly, by keys or script |
| Built-in SSH | no | no | yes |
| Screen reader support | **no** | yes | limited |
| Configuration | palette and text file | settings window and JSON | Lua |
| Platforms | Windows x64 | Windows | Windows, macOS, Linux |
| Maturity | days old, partly untested | years of daily use | years of daily use |

## Reading it
- **To work in today**: Windows Terminal. It has search, which you will miss in
  berth first, and years of use behind it. berth has an open question about
  occasional half-second stalls when drawing (MEASUREMENTS.md).
- **Where berth is ahead**: output speed, sessions without any setup, agent status, uniform
  chrome by default, and every preference switchable while you look. Its working
  set is the smallest, but its private memory is not: WezTerm's is lower.
- **For your own implementation**: decide early about the ConPTY you ship. It
  matters more for speed than the renderer does.
