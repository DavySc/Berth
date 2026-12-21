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
Done and merged (Opus review + mingw/Wine tests for each, except small ones noted in the PR; no MSVC or window run):
1. Token core: `lb changes --since N`, `lb show --new` (PR 25).
2. PR 24: Berth's folder on every pane's PATH (verified on Windows by the Windows thread), importer.c link fix, analyzer fixes.
3. `lb move N --before/--after M|--top|--bottom`, `pos` (log version 4), board.c reads it (PR 29).
4. `lb do TITLE`, `lb done` records git's change count, `hooks.txt` with a quiet runner (PR 30).
5. HANDOFF.md (PR 28), web prototype on phones (PR 26-27; also a private artifact "Task board prototype").

Steps in order (each is one PR; read design/tasks.md first). Items 6-9 are written blind (no window here): they need the morning visual check. Still to do: the command menu (item 8, palette.c) and the host adapter (item 10).
6. DONE blind (PR 33): board drag polish: dropping in the same column draws an insertion line and runs `lb move` (logic tested under Wine, drawing not looked at).
7. DONE blind (PR 34): board watches the log file (size/time of logbook.db and -wal every 100 ms tick, a 5 s fallback) and shows moves at once (`board_apply_op`/`board_apply_reorder`, pure and tested), taking them back on the next read if lb refused.
8. Triage flag DONE blind (PR 35): `lb triage`, header `N new`, `new` on an unseen idea's second line. The command menu (everything in `palette.c`) is NOT done: next.
9. DONE: output budgets in test_lb (`test_budgets`: `ls` is capped at 30 rows with "... and N more", `ls --limit 0` lists all; next/changes/status/note/show --new have token limits).
10. Host adapter: identity, liveness, status behind one interface in `lb.c`/`lb_main.c` (today `berthctl ls --json`, OSC 7501, BERTH_* env). Then standalone (design/standalone-proposal.md sections 11 and 19): web board on `lb`, generic host, packaging, cross-OS CI.
NEXT STEPS: (a) the morning check below, fix what it finds; (b) the command menu: every board/lb action listed and runnable in one searchable list (`palette.c`, `boardwin.c`; reuse `board_op_args`, `run_args`); (c) item 10, the host adapter, which needs no window.

## Refine, follow-ups, auto pickup (Davy, 2026-12-21)
Asked for: easy create/edit of a full task, ready tasks picked up automatically, agents creating follow-up tasks, `lb prune`.
1. DONE (this PR): task document (`lb add/edit --from FILE|- | --open`, fields title/status/prio/agent/dir/checks/after/brief/accept, log version 6 with agent, dir, parent, unvetted). Agent-made tasks are ideas linked to their parent (max 5 per task, same title refused); only a person readies or reopens; `lb do` tasks come back as ideas if released. `dir` is stored; the board's start (step 3) will open the tab there.
2. DONE blind (this PR): board keys E (edit the selected card) and Shift+N (new task) run `lb edit N --open` / `lb add --open` as a separate process (`run_editor` in boardwin.c, up to 5 h, its first line comes back as a toast). Needs the Windows check: Notepad opens, save+close applies, the card changes.
3. DONE blind (this PR): auto pickup. Setting "Start ready tasks by themselves, agents at once" (Agents group, off by default; 1,2,3,4,6,8). Pure rules in boardcols.c (`board_autopick`, `board_working`, `board_auto_limit`); the driver is `autopick()` in boardwin.c, run from `tasks_tick` after each read of the log (the log is read every 5 s or on a change even with the board closed). One start at a time, the next waits until the last has claimed (or 20 s); each task is tried once per run of Berth (forgotten when you press R or Enter on it); new tab in the background (`app_start_task_dir`), in the task's `dir`, with its `agent`. Two windows with the setting on can both try: the claim lets one win.
4. DONE: `lb prune --older 90d [--yes]` (a person only, counts without --yes, at least 7 days, removes finished tasks with their findings, events and waits).
Known gaps from the review: `--open` can overwrite a change made meanwhile (no check of `updated`); an agent with no claimed task has no follow-up limit.

## Improvement proposals from Davy (2026-12-21), built
- PR A (lb): `lb start N` prints the short read and marks it read (`lb run`/`lb do` keep the one-line answer); the follow-up event is named in the changes feed (`#1 follow-up #4 added`; it does not force a full re-read); `lb next` says why it is empty (waiting on which tasks, how many ideas); `lb triage` groups what agents proposed under their parent.
- PR B (board): tabs started from the board are named "#N title" (app_start_task_dir takes a label); a finished card shows its Result on the second line and in the drawer ("Result: ..."), read as the first 160 bytes on one line. Dead claims: `lb ls` (run by the board every 5 s open, 30 s closed with auto on) already releases claims whose pane berthctl answers as gone, so no new code. Blind (window code): the tab label and the drawer look, Windows pass items 11-13.

## Task log as a library (Davy, 2026-12-21: may go into todos-odin instead of Berth)
DONE (this PR): `taskboard/` builds the core (lb, lb_live, agents, importer, board) as `libtaskboard.a` plus a generic POSIX host (`host_posix.c`, a working `lb` for Linux/macOS), `make -C taskboard check` runs test_lb and a smoke test (verified natively here). `tests/layering.py` has a CORE rule so the core includes only itself, libc and SQLite. Fixed on the way: board.h lacked `<stddef.h>`. Read `taskboard/README.md` for the seam (`LbEnv`) and the open boundaries. Not done: boardcols needs `Box` from layout.h; env names still BERTH_*; no liveness/launch/editor in the POSIX host; no macOS or CI run; todos-odin repo not looked at (not attached to the project).

## Open work
- No open PRs from this thread. Windows thread: owns real-machine testing (`build.bat check`).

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
8. Board (Ctrl+Shift+K): drag a card within Ideas / Can start / Doing: an accent line shows the gap, the footer says "Drop to put it here", on release the card lands there and `lb ls` agrees. Dragging a waiting (dimmed) card among the others should toast a refusal. Done column cards do not reorder.
9. Instant feel: with the board open, run `lb note` or `lb start` from another pane: the card/count changes within a fraction of a second (no 1.5 s wait). Press R on an idea: it jumps to Can start at once; do a move lb refuses (a waiting card among others): it snaps back with the toast. Check the board does not flicker or reload in a loop while idle.
10. `lb import <issue link>` in a pane, open the board: header says `1 new`, the idea's second line starts `new`; press R on it: the mark goes. Import from a link pasted into the board's N box too.
11. Select a card, press E: Notepad (or %VISUAL%/%EDITOR%) opens with the task as a document; change the title, save, close: the card shows the new title within a second and a toast says "#N edited". Shift+N: an empty document; fill in a title, save, close: a new idea appears. Close without a title: "nothing added".
12. Settings (Ctrl+Shift+P): set "Start ready tasks by themselves" to 2. With a ready task and an agent in agents.txt: a new tab appears in the background (the tab you type in keeps focus), runs `lb run N`, the agent starts, the board header says "auto 2 at once". Add two more ready tasks: only 2 run at once; finishing one starts the next. Make an agent that exits at once: it is not started again in a loop. An idea or an unseen import is never started.
13. (Add here for each new step: what to click, what to expect.)

## Not verified anywhere yet
Board look and drag on screen; MSVC strict build of lb files and the board; `build.bat` link of board.c + sqlite3.obj; CONOUT$/WSL tty bytes reaching Berth; real Android keyboard on the web prototype.
