# berth: a preference lab for your terminal

A small Windows terminal in C, built on libghostty-vt, made for finding out what
you like before you write your own. Change things while you use it, then record
your verdicts in [PREFERENCES.md](PREFERENCES.md).

## Run

```powershell
.\build.bat
```

```powershell
.\build\berth.exe
```

Needs Visual Studio with the C++ workload. `check-screen.bat` measures frame
pacing and latency on your screen.

## Check

```powershell
.\build.bat check
```

Everything, in about eight minutes; needs Python. Name stages to run only those,
for example `.\build.bat check unit ui`.

| Stage | What it does | Code |
| --- | --- | --- |
| `vendor` | the checked-in binaries are the ones recorded | `vendor/SHA256SUMS` |
| `layers` | pure modules include nothing of Windows; every header states its contract | `tests/layering.py` |
| `unit` | pure logic, what a window looks like, what keys and the mouse do, the session through random histories, and the conformance tables of the terminal core; release and AddressSanitizer | `tests/test_core.c`, `tests/test_frame.c`, `tests/test_modes.c`, `tests/sim.c`, `tests/conformance/*.txt` |
| `analyze` | MSVC static analysis | |
| `fuzz` | the settings, message, text and conformance-table parsers | `tests/fuzz_*.c`, `tests/corpus` |
| `ui` | scripted hidden windows, release and AddressSanitizer | `tests/ui/*.txt`; commands at the top of `src/script.c` |
| `lines` | screenshots read back: dividers and box characters join | `tests/check_lines.py` |
| `sessions` | reattaching, resizing under output, ending, floods, who may open the pipe | `tests/sessions.py` |

The tests start their own sessions and leave yours alone. `build.bat test` runs
only the unit tests.

## Conformance tables

`tests/conformance` is a portable spec of what a terminal does with a byte
stream: case tables in plain text that any implementation can read, with
berth's own results reported on every run. Cases state what is correct (xterm
and DEC's manuals as the reference); where this build differs, the case is
marked and the mark is visible until the difference is gone. See
[tests/conformance/README.md](tests/conformance/README.md).

## Sessions

Closing the window leaves your programs running. Open berth again and the tabs,
splits, window size, screen contents and scrollback come back.

| You do | What happens |
| --- | --- |
| Close the window | Everything keeps running |
| Close a pane (Ctrl+Shift+W) or exit the shell | That program ends |
| Click × on a tab, or middle-click the tab | Every program in that tab ends |
| Open a second window | It gets its own session; reopening picks them up again |
| Palette: **Quit and end every program in this window** | This window and its programs end; other sessions run on |
| `.\build\berth.exe --kill` | Ends every session |

Setting **When the window closes** (`on_close`) switches back to ending
everything, to compare. Sessions do not survive signing out or restarting Windows.

A background process (`berth.exe --host`) holds the programs. It keeps running
after you rebuild, so a new window shows your old sessions; changes to the host's
own code take effect after `--kill`. Its programs have the environment of the
window that started it.

## Driving Berth from a program

`berthctl.exe` (built beside `berth.exe`) lets another program, or an agent running in one pane,
see and drive the panes of a running session. It is a console program, so a shell waits for it
and sees its exit code.

```
berthctl ls                          one line per pane: id, size, state, status, title
berthctl capture 2 --rows 40         the last 40 rows of pane 2 as text
berthctl send 2 "dir" --enter        type into pane 2
berthctl wait 2 --timeout 30000      wait for its program to exit; ends with the program's exit code
berthctl events --json               what happens to the panes, one JSON object per line
berthctl skill show                  a guide for an agent, made from the program's own command table
berthctl help                        every command, option and exit code
```

Every program started in a pane has `BERTH_PANE` (its own pane number) and `BERTH_SESSION` in its
environment, so it can name itself: `berthctl --session %BERTH_SESSION% capture %BERTH_PANE%`.
`BERTH_HOST` is the id of the host process (16 hex digits, the same as `host` in `berthctl ls --json`). Pane
numbers start at 1 again in every new host, so a program that remembers a pane across restarts keeps the pair
(`BERTH_HOST`, `BERTH_PANE`): the same pane only if both match.
Without `--session`, `berthctl` looks for the numbered sessions 1 to 8 and uses the one that is running (it says so if there are several). A session started with a name needs `--session NAME`.

Exit codes: 0 done; 1 the host said no (no such pane, busy, too big, limit); 2 usage; 3 no Berth is
running; 4 control is off, full or too old; 5 the host cannot do that yet. `wait` ends with the
program's own exit code, 124 on timeout, 125 if the pane went away; its first line says which.

**Control can be turned off**: setting `control = off` (group Agents) ends every control connection and
refuses new ones, **once a window has sent it to the host**: a host left running by an older build
ignores the setting until it is restarted (`berth --kill`), and a surviving host keeps its last value
until a window attaches. It is on by default. It stops `berthctl` and other control clients, not a
hostile program of yours that speaks the window protocol. What it opens, to whom, and what is not checked is in
[design/control-threat-model.md](design/control-threat-model.md): anything running as you can read and
type into your panes, as it could before.

## Tasks for agents (`lb`)

`lb.exe` (built beside `berth.exe`) is a task log that people and agents share, made to cost few tokens: an agent
reads one short answer, not a file. `lb next` shows what may be started, `lb start N` claims it for the pane you
are in (a claim ends by itself when that pane goes away), `lb show` brings back brief, summary and the last findings,
`lb note`, `lb checkpoint` and `lb done` write to it. `lb skill` prints the text for an agent's CLAUDE.md, `lb help`
lists everything. The log is `%LOCALAPPDATA%\Berth\logbook.db`; agents in WSL run `lb.exe` and never open the file.
The task board (Ctrl+Shift+K) shows four columns over the panes: Ideas, Can start, Doing and Recently done. Arrow keys pick a
card, Enter jumps to the pane (Doing) or starts the task in a new tab (Can start; `lb` must be on the shell's PATH), Space opens
the details, **R** makes an idea ready (or reopens a finished task), **P** turns a ready task back into an idea, **N** opens a tab
with `lb add ""` typed, **/** filters. Cards can be dragged: to another column to move them (Doing to Can start asks first, then
gives the claim back), onto an idle tab to start the task there. Esc cancels a drag. The board reads the log and writes nothing
itself; every move is `lb.exe` run on its own.
**N** opens a box on the board: type a title, or paste a link to a GitHub issue or pull request or an Azure DevOps work item (Ctrl+V), and Enter adds it. A link is fetched with your own `gh` or `az` (so Berth holds no token and uses your sign-in), becomes a card, and the same link again updates that card instead of making another (`lb import URL [--ready]` does the same from a shell). What the issue says is stored as the brief, marked as text from outside. **A** picks which agent a start uses, and Enter on a Can start card (or dropping it on a tab) runs `lb run N --agent X` in that tab: it claims the task and starts the agent, which is told to run `lb show` and nothing else, so no task text ever lands on a command line. Agents are listed in `%LOCALAPPDATA%\Berth\agents.txt` (`LB_AGENTS` overrides), one per line, claude by default:

```
claude = claude {prompt}
codex = codex {prompt}
zcode = "C:\Program Files\Z\zcode.exe" {prompt}
wsl-claude = wsl.exe -e claude {prompt}
default = claude
```
`{prompt}` and `{task}` are replaced; `lb agents` shows what is known.

**Checks.** `%LOCALAPPDATA%\Berth\checks.txt` (`LB_CHECKS` overrides) names the deterministic checks of your builder and test suites, in the same format:

```
build = build.bat check
sqldiff = dotnet test SQLDiff.sln -c Release
default = build
```
`lb done` runs the task's checks first (a task names them with `lb edit N --check build,sqldiff`, or `lb add ... --check`; a task with none runs the `default` ones) and refuses to finish unless every one exits 0. What a failing check printed (the end of it) goes to the agent and into the findings, so it can fix it and run `lb done` again; `lb check [N]` runs them without finishing. A check runs in the folder `lb` was run from, with no window, at most 30 minutes. Only a person sets a task's checks or finishes it with `--no-check`: a task names checks, never commands, so an agent or an imported issue cannot make `lb` run anything. The board shows "check failed" or "checks passed" on a card. How it works, and what was checked: [design/tasks.md](design/tasks.md).

### Limits

| What | Limit | Past it |
| --- | --- | --- |
| Panes in one session | 64 | the new one fails to start, the window is told |
| Panes in a tab, tabs in a window | 16, 24 | the window refuses |
| Sessions started without a name | 8 (numbered 1 to 8) | |
| Scrollback per pane | 1000, 10000 or 100000 lines, or off, and at most 64 MiB | the oldest lines go |
| Control connections | 4; 16 waits each; one capture at a time | the fifth is told "full" (exit 4); "limit", "busy" |
| One capture | 64 MiB of text and 32768 rows read | "too big": try fewer rows with `--rows` (blank rows at the end count toward the 32768) |
| One request to the host | 2 MiB | the connection is closed |

## How to explore

1. **Ctrl+Shift+P**, or a click on "settings" in the bottom right, opens every
   setting and command. Type to filter, Left/Right changes a value while you watch.
2. **Try the four presets** first (Quiet, Familiar, Multiplexer, Agent
   dashboard). They are whole styles, so you learn your direction quickly.
3. **Ctrl+Shift+B** flips the last change back and forth. This is the quickest
   way to answer "which of these two?".
4. Run both demos from the palette: **fake coding agent** (status indicators) and
   **colors, styles and symbols** (themes and fonts).
5. **Ctrl+Shift+S** saves to `%APPDATA%\berth\berth.conf`. Editing that file
   updates a running berth. A preset replaces your settings (not font or shell),
   so save before trying one if you want to get back.

### Look of the tabs and panels

| Setting | Choices | What changes |
| --- | --- | --- |
| `ui_style` (Tabs and panels) | `soft`, `flat` | rounded raised tabs, number badges, hover highlights and a floating settings panel; or the plain rectangles |
| `tab_line` (Line between tabs and terminal) | `off`, `on`, `card` | `card` puts the terminal in a rounded outline |

## Keys

| Action | Direct style | Leader style (tmux-like) |
| --- | --- | --- |
| New tab / close pane | Ctrl+Shift+T / W | leader c / x |
| Split right / down | Ctrl+Shift+D / E | leader v / s (or % / ") |
| Move between panes | Alt+arrows | leader h j k l or arrows |
| Resize pane | Alt+Shift+arrows | leader H J K L |
| Switch tab | Ctrl+Tab, Alt+1..9 | leader n / p / 1..9 |
| Zoom pane | Ctrl+Shift+Z | leader z |
| Jump to the pane that needs you | Ctrl+Shift+J | leader a |
| Task board: columns, drag a card to move it or onto a tab to start it | Ctrl+Shift+K | leader t |
| Scroll to the previous / next shell prompt (needs OSC 133 marks; not in full-screen programs) | Ctrl+Shift+Up / Down | leader { / } |
| Undo closing a pane (the program keeps running for 10 seconds; not for a whole tab) | Ctrl+Shift+U | leader u |
| Back / forward through panes you were in | Ctrl+Alt+Left / Right | leader < / > |

Both styles: copy/paste Ctrl+Shift+C/V, font size Ctrl+= / - / 0 or Ctrl+wheel,
scroll Shift+PgUp/PgDn and Ctrl+Shift+Home/End, full screen F11. Drag to select
(Alt+drag for a block, double click word, triple click line); hold Shift to
select inside programs that use the mouse.

### Search, copy mode, links, folders

| You want | Do this |
| --- | --- |
| Search the scrollback | **Ctrl+Shift+F** (leader /), type. Enter or Up goes older, Shift+Enter or Down newer, Esc closes. Upper and lower case ASCII match each other |
| Select with the keyboard | **Ctrl+Shift+X** (leader [) |
| Jump between split panes | **Ctrl+W** then **h j k l**. Only while the tab is split. Any other key goes to the program together with the Ctrl+W; Ctrl+W twice sends one (`vim_panes = off` turns it off) |
| Rename a tab | **Ctrl+Shift+R** (leader ,), or double-click it. An empty name follows the program again |
| Type a file's path | **Drag the file** onto a pane. It is quoted for cmd and PowerShell, and Enter is left to you |
| Start in a folder, or with a command | `berth -d FOLDER`, `berth -- ssh me@host`. With programs still running, this adds a tab beside them |
| Open a web address | **Middle-click** it (hold Shift too inside programs that use the mouse). http and https only. A middle click anywhere else still pastes |
| A new tab or split where you are | Just open one: cmd and PowerShell panes start in the focused pane's folder |

Copy mode:

| Keys | Do |
| --- | --- |
| h j k l, arrows | move |
| w b e | next word, previous word, end of word |
| 0 ^ $ | start of line, first character, end |
| g G, H M L | oldest line, newest; top, middle, bottom of the view |
| PgUp PgDn, Ctrl+U Ctrl+D | page and half page |
| v, V, Ctrl+V | select characters, lines, a block |
| y or Enter | copy and leave |
| / then Enter, n N | search and jump to the match; older, newer |
| Esc, q | drop the selection, leave |

To learn its folder, berth wraps the prompt of the cmd and PowerShell panes it
starts, so they report it (the sequence Windows Terminal reads, OSC 9;9). The
prompt looks the same. **New tabs and splits open in** (`new_dir = home`) turns
this off. WSL panes start in the home folder. **Shell for new panes** (`shell`) can
be `pwsh`, `powershell`, `cmd`, `wsl` or `nu` (Nushell; if `nu.exe` is not on the
PATH, berth says so and starts PowerShell). Nu reports its own folder (OSC 7). **Middle click opens addresses in
text** (`plain_links`) turns plain addresses off.

## Code map, in a sensible reading order

Every header starts by saying which thread may call it, which locks it expects and
what it owns. Modules are *pure* (C and libghostty-vt only: testable, the same
answer every time) or *thin* (they talk to Windows). Thin includes pure, never the
reverse; `tests/layering.py` holds the two lists and checks it.

| File | What it teaches |
| --- | --- |
| `src/pty.c` | ConPTY (bundled or the one in Windows), job object, reader and writer threads, teardown |
| `vendor/conpty` | Microsoft's newer console host, copied next to `berth.exe`; `conpty = system` turns it off |
| `src/session.c` | every rule of the session host: panes, attaching, what is sent when. No Windows in it |
| `src/mirror.c` | the rules for the window's copy of a terminal |
| `tests/sim.c` | plays pipe, windows and programs around those two, and checks that the copies stay true |
| `src/host.c` | threads and handles around `session.c`: everything arrives in one inbox |
| `src/client.c`, `src/pane.c` | the window's side: attaching, mirroring each terminal |
| `src/wire.c`, `src/link.c` | message format; the named pipe, who may open it |
| `src/queue.c` | the byte queue between threads |
| `src/term.c` | what host and window both do with a libghostty terminal, including the callbacks that keep a pane's `PaneMeta` |
| `src/render.c` | drawing, step one and three: reading the panes into a snapshot, handing the result to the GPU |
| `src/frame.c` | step two: the snapshot turned into rectangles; panes, tabs, status bar, settings panel. Pure |
| `src/glyph.c` | fonts, rasterizing once, the atlas cache, box characters |
| `src/gpu.c`, `src/cell.hlsl` | Direct3D 11: swap chain, one instanced draw, ClearType blending |
| `src/keymap.c` | who gets a key: shortcuts, leader key, the palette, a mode, the program. Pure |
| `src/importer.c` | what a link means, the gh or az command for it, reading its answer (pure; JSON and HTML as little as it needs) |
| `src/agents.c` | the agents file: names, command lines, the prompt an agent starts with (pure) |
| `src/board.c`, `src/boardcols.c`, `src/boardwin.c` | the task board: reading the log (SQLite, read-only); columns, card states, drop rules and geometry (pure); keys, mouse, drag and the `lb.exe` it runs |
| `src/search.c`, `src/copymode.c` | scrollback search; selecting with the keyboard. Both pure: a terminal and a key in, what should happen out |
| `src/pointer.c`, `src/urls.c` | what the mouse does to a terminal; which addresses may be opened. Pure |
| `src/modes.c` | doing what search and copy mode ask: locks, clipboard, toasts, redraws |
| `src/input.c` | Windows keys to ghostty's encoder, dead keys, AltGr, paste |
| `src/mouse.c` | clicks on tabs and dividers, dragging, reporting the mouse to programs |
| `src/text.c` | finding addresses and words, checking a reported folder (pure, fuzzed) |
| `src/main.c` | window, tabs, splits, commands, settings file |
| `res` | the icon: two drawings and the script that makes `berth.ico` from them |
| `src/settings.c` | one table drives the palette and the config file |
| `src/layout.c`, `src/status.c`, `src/workspace.c` | pure logic: split tree, OSC 7501 records, saved layout |
| `src/check.h`, `src/limits.h` | `ASSERT`: what must never happen, checked in every build; sizes modules share |

## Not here yet

Restoring sessions after a reboot, a scripting pipe, ligatures, color emoji,
regular expressions in search. See [NOTES.md](NOTES.md) for what has and has not
been tested.

Planned (the target is a terminal that holds up to a high engineering standard):

- OSC 7577 signed resume.
- Inline IME composition through IMM32.

## Known limitations

- **No screen reader support.** UI Automation is not implemented, so Narrator,
  NVDA and JAWS see nothing in the terminal. It is left out for now because it
  adds a large, threaded COM surface; the screen state is meant to stay cheap to
  snapshot so it can be added later.
- **IME:** only IMM32 is planned, not the Text Services Framework. Voice typing
  and handwriting input may work only partly.
- **Windows 10 or 11, x64 only.** No ARM64, no Linux.
- **`vendor/ghostty-vt` is a checked-in binary.** Its source commit and Zig
  version are recorded in `vendor/ghostty-vt/SOURCE.txt`, but it cannot yet be
  rebuilt from this repository.
- **Most checks have only been run by the author, on one machine.** There is
  no hosted CI yet.

## License

[MIT](LICENSE). Bundled third-party software and its licences are listed in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
