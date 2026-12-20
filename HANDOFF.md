# Handoff: where the work is and how to continue

For whoever picks this up (another account or session). Update this file in every PR. Last updated: 2026-12-20, by the thread "Make the task board a standalone app".

## Product in one paragraph
Berth is a Windows terminal (GPU renderer, session host, control CLI `berthctl`). On top of it sits `lb`: a task log for agents (SQLite, one global file `%LOCALAPPDATA%\Berth\logbook.db`), a task board inside Berth (Ctrl+Shift+K), agent launch (`agents.txt`), issue import (`gh`/`az`), and checks (`checks.txt`). Goal set by Davy: instant feel, token saving, excellent integration, a beautiful app; Berth first, standalone distribution last.

## Key docs (read in this order)
1. `design/standalone-proposal.md`: the plan for the standalone app (sections 11, 15-19 are current: phases, service decision, simplification pass, what to build in Berth first).
2. `design/tasks.md`: what `lb` and the board do today and why (claims, sweeps, board, import, checks, change feed, `show --new`).
3. `design/rex-lessons.md`, `design/control-threat-model.md`: control API design and threat model.
4. `prototypes/taskboard-web/index.html`: one-file web board prototype (touch drag, new idea, bottom sheet); private artifact "Task board prototype".

## Build order (Berth first), with state
1. Token core: change counter `lb changes --since N`, `lb show --new`, budget tests. DONE (PR 25).
2. Panes get Berth's folder on PATH + analyzer fixes: PR 24 (branch `fix/panes-path`). See "Open work".
3. Reordering inside a column (`lb move`, fractional `pos`), then the board's drag polish (lift, insertion line, motion; `boardwin.c`/`frame.c`).
4. Instant feel: board watches the log file instead of polling every 1.5 s; optimistic moves with rollback.
5. Deterministic tooling: `lb do "title"`, `lb done` records files touched and diff stat, `hooks.txt` (person-owned commands on state changes).
6. Keyboard polish: triage flag for imports (a flag on Ideas), everything in the command menu.
7. Decouple: host adapter (identity, liveness, status) behind one interface in `lb.c`/`lb_main.c`.
8. Standalone: web board on `lb`, generic host, packaging, cross-OS CI. A background service only if measurements miss the 50 ms budget (design section 15).
NEXT STEP: see "Open work" below; then item 3.

## Open work (update this list)
- PR 24 (`fix/panes-path`) merged: Berth's folder first on panes' PATH, importer.c linked into berth.exe, analyzer fixes. Tested with mingw+Wine (test_lb, importer, checks, board pass; PATH logic run in a harness). The MSVC `/W4 /WX` build and a real pane have NOT run.
- Reordering in `lb`: `lb move N --before/--after M|--top|--bottom`, `pos` (log version 4), board.c reads it. Landed with this update. Also landed: `lb do`, `done` records git's change count, `hooks.txt` (see design/tasks.md). NEXT: the board's drag polish (insertion line, lift, call `lb move` on drop) in `boardwin.c`/`frame.c`, which needs a real window to look at.

## Rules (Davy's)
- One PR per step. Merge yourself after an Opus review (Agent with model opus, give it the diff and ask for real bugs only) plus tests. Davy accepts Wine/mingw testing instead of his Windows machine ("alien"); the alien is only for critical paths and for what cannot run elsewhere (MSVC `/W4 /WX`, `build.bat` links, real window/GPU/ConPTY).
- Use judgement on design; do not ask for what can be undone. Threads may merge their own PRs.
- Keep PR bodies starting with the attribution lines the session context gives; assign DavySc.
- Never put task or issue text on a command line; checks/agents come from person-owned files only.

## Testing without Windows
- Install once: `apt-get update && apt-get install -y gcc-mingw-w64-x86-64 wine64`.
- Portable logic (lb, agents, importer, board, checks) also builds natively with gcc: compile `vendor/sqlite/sqlite3.c` once (`gcc -O1 -c vendor/sqlite/sqlite3.c -o /tmp/b/sqlite3.o -DSQLITE_THREADSAFE=0`), then e.g. `gcc -o /tmp/b/test_lb tests/test_lb.c src/lb.c src/lb_live.c src/agents.c src/importer.c /tmp/b/sqlite3.o -ldl -lm` and run it from `/tmp/b`. File lists per test are in `build.bat`. test_board/test_checks do not link natively (Windows-only code); build them with mingw.
- mingw + Wine: `x86_64-w64-mingw32-gcc ... -o x.exe`, run `env -i PATH="$PATH" HOME="$HOME" WINEPREFIX=/tmp/wp3 WINEDEBUG=-all /usr/lib/wine/wine64 x.exe` (default env makes wine abort; recreate the prefix if it does). `pty.c` and the window code do not build with mingw. `test_link.c:31` fails under Wine on main too (pipe security). test_conformance must run from the repo root.
- Web prototype: Playwright is installed (`require('playwright')`), use a Pixel 7 profile for touch.

## Windows (alien) morning checklist, ordered
Run `build.bat check` first (MSVC `/W4 /WX`, links, all tests). Then by hand:
1. Open Berth, open a new pane: `where lb` and `where berthctl` find Berth's folder (PR 24). In WSL, `export WSLENV=$WSLENV:BERTH_HOST:BERTH_PANE:BERTH_SESSION`.
2. `lb add "x" --ready`, `lb start 1` in a pane: the tab shows `#1 x` (OSC 7501); `lb hooks` output works with Claude Code.
3. Ctrl+Shift+K: the board looks right; drag a card between columns and onto a tab; Enter starts an agent in a new tab; N adds an idea; paste an issue link imports it.
4. `lb done` runs `checks.txt` checks and refuses on failure.
5. In a pane inside a git repo: `lb do "try it"`, edit a file, `lb done ok`, then `lb show --all`: a `changes: N files changed...` finding is there. In a WSL folder too (untested).
6. Put `done = cmd /c echo {task} >> %TEMP%\hook.txt` in `%LOCALAPPDATA%\Berth\hooks.txt`, finish a task: the file gets a line. (Check the quoting of `>>`; if it fails, use a .cmd file.)
7. `lb move 3 --top` then open the board: the card order matches `lb ls`.
8. (Add here for each new step: what to click, what to expect.)

## Not verified anywhere yet
Board look and drag on screen; MSVC strict build of lb files and the board; `build.bat` link of board.c + sqlite3.obj; CONOUT$/WSL tty bytes reaching Berth; real Android keyboard on the web prototype.
