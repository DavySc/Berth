# Task tracking for agents (`lb`)

Goals, in Davy's order: save tokens, and make several agents easy to follow. Origin: the design
notes of 2026-12-20 (claims, append-only findings, compact reads, from Billet). This file is what is
built and why it differs from those notes.

## Pieces

| Piece | State | What it does |
| --- | --- | --- |
| Host id (`BERTH_HOST`, `ls --json` `host`) | merged, PR 13 | names a pane across host restarts: pane numbers start at 1 again |
| `lb.exe` | this PR | the task log: tasks, claims tied to panes, findings, compact reads. Own SQLite file |
| Tab status and task number | this PR | `lb start/done/release/status` send OSC 7501 with `#57 Title`; the tab row shows it with no change to Berth's code |
| Hooks and the CLAUDE.md text | this PR | `lb hooks [--wsl]` prints the Claude Code hooks (heartbeat + tab); `lb skill` the CLAUDE.md text |
| Task board (Ctrl+Shift+K) | #16, this PR | columns and cards over the panes, keyboard and drag; reads the log read-only (`board.c`), moves through `lb.exe` |

## Rules (kept by `src/lb.c`, tested in `tests/test_lb.c`)

- A claim names **(session, host, pane)**. Each Berth window is a session with a host of its own;
  `lb` asks `berthctl --session S ls --json` for the session of each claim and nothing else.
- **No watcher.** Every `lb` command that finds a claim first asks Berth which panes live and releases
  the claims of the dead, putting their task back to `ready`. Nobody has to keep a process running, and
  nothing is lost across a reboot. The board refreshes on Berth's pane events, which is what keeps it
  swept.
- **Unknown is not dead.** If `berthctl` is missing, refused (control off), cannot find a host or answers
  garbled, nothing is released: berthctl's "no host" also happens when Berth runs with another elevation
  or account, where every pane lives. Only a list that names the session's host and lacks the pane releases.
  So claims stay while Berth is down, and are released when a host for that session answers again.
- **An old answer never releases a new claim.** `lb` notes the newest event before it asks Berth, and
  releases only claims made at or before it (`claim_ev`). Checks and writes of one command are one transaction.
- One task per pane, one pane per task. `start` refuses a taken task and says so in a line an agent can act on;
  `--takeover` is the explicit way past a claim you know is stuck. `proposed` tasks cannot be started: a person says `ready`.
- Findings are only added. `checkpoint` stores a summary and the short read hides what came before it;
  `show --all` has everything. The short read is the last 5 findings after the summary, so resuming costs
  about the same on day 1 and day 30 (tested: under 400 tokens with 40 findings; `--tokens` prints the cost).
- Only a Windows `lb.exe` opens the database. WAL does not work between WSL and Windows file systems, so agents in
  WSL run `lb.exe` and never the file. The database is `%LOCALAPPDATA%\Berth\logbook.db` (`LB_DB` overrides).

## What the model checking said (`design/tla/`)

`BerthClaims.tla` is the original watcher model. Its `Claim` reads Berth and writes in one atomic step,
which the real flow cannot. `BerthClaimsLB.tla` models what is built: a two-step claim (read Berth, then
write in one transaction) and a Sweep on every command.

- Shipped (Sweeper = TRUE), 2 tasks, 2 panes, 2 hosts: 3,066 distinct states, no error.
- Without the sweep (`BerthClaimsLB-nosweep.cfg`): `StaleClaimsCleared` fails in 9 steps. A pane starts a
  claim, closes, the watcher reconnects and sees nothing to release, then the write lands on the dead pane
  and nothing ever clears it.
- Honest scope: the window needs `lb` to outlive its pane's program. The pane's job object kills the tree,
  so this is rare, but a watcher-only design would leave the claim for good when it happens.

Run: `java -cp tla2tools.jar tlc2.TLC -config BerthClaimsLB.cfg -deadlock BerthClaimsLB.tla`

## Decided without asking (Davy can reverse any of these)

- Claims are swept lazily, not by a watcher.
- One global task log per user, not per project. A `project` column is cheap to add later.
- The board is one surface with a detail pane; the drawer from the canvas is not a third surface.
- OSC 7501 through the tty is the hook route for status; `berthctl status` is the fallback if the write does not
  reach Berth from WSL. Not tested here (needs Davy's machine).

## The tab

The tab already shows a pane's status word and message (OSC 7501, `frame_summary_add`). So the task number is
not a new Berth feature: `lb` sends `state=working:app=lb:msg=<base64 "#57 Fix exporter">` when a pane starts
a task, and the hooks (`lb hooks`) keep it current: working on every tool call, blocked with a kind on a
permission prompt or question, done on Stop. `lb.exe` writes to `CONOUT$`; a hook in WSL has no Windows console,
so `lb hooks --wsl` has it print the bytes (`--print`) and the shell sends them to its own `/dev/tty`.
Not tested here: whether those bytes reach Berth from WSL (needs Davy's machine).
Hooks end in `|| true`: a hook that exits 2 would block Claude Code. In WSL, `lb.exe` only sees
`BERTH_HOST`/`BERTH_PANE` if `WSLENV` lists them (`export WSLENV=$WSLENV:BERTH_HOST:BERTH_PANE:BERTH_SESSION`);
berth could set that in the pane environment itself, a follow-up that needs a Windows test.

## The board

A view over the panes (Ctrl+Shift+K), drawn by `frame.c`; the state is in `boardwin.c`, the rules in `boardcols.c` (pure, tested).
Four columns: Ideas, Can start (tasks waiting for others sit here, dimmed), Doing, Recently done (the latest ten, of any age). A card
has seven looks: idea, can start, waiting, doing here, doing elsewhere, quiet for 30 minutes or more, done.
The view reads the log itself, read-only, at most every 1.5 s, so `lb` is not needed to look. The window never writes to the
log: a move is `lb.exe ready|propose|release --force|reopen N`, started on its own with an environment without `BERTH_PANE`
(`--force` is only honoured without any `BERTH_*` variable; an agent that clears them could still use it, so it guards against mistakes and is not a lock), and the log is read again when it finishes. One at a
time; a refusal's first line shows as a toast.

| From | To | Result |
| --- | --- | --- |
| Idea | Can start | `lb ready N` (key R) |
| Can start, waiting | Ideas | `lb propose N` (key P) |
| Doing | Can start | asks first, then `lb release N --force`; the agent in the pane keeps running |
| Done | Can start | `lb reopen N`: back to ready, its findings kept |
| Can start | an idle tab, or + | `lb start N` typed in that tab's pane (a pane that is working or blocked refuses) |
| anything else | | refused, and the footer says why. Finishing needs a result, so it is never a drop |

Enter on Doing jumps to the pane if the claim's session is this window's and the pane exists; Enter on Can start opens a tab
and types `lb start N`, so the claim is the pane's and you see it happen. A claim on a dead pane is released only when `lb`
runs, so while the board is open `lb.exe ls` runs in the background (at most every 5 s). The window does not know its host's id,
so in the seconds after a host restart a stale claim could still point at a new pane with the same number (the sweep clears it);
passing the id to the window would close that, at the price of a window protocol change.
Dropping a card in its own column puts it in order: `board_insert_at` (pointer height to a gap) and `board_reorder_args` (gap to `lb move ID --top|--bottom|--before M`) are pure and tested; the frame draws an accent line in the gap and the footer says "Drop to put it here". Refusals (a waiting card dropped among the others, a column of finished tasks) come back as lb's first line in a toast.
The details drawer shows the card and the command that picks the task up again; it does not show the findings (`lb show N`).
Not verified here: how it looks and drags (no Windows), the build.bat link lines, and that `lb` is on the shell's PATH in a new pane.

## Agents and new cards

`lb run N [--agent X]` is `lb start` plus launching the agent in the same pane, waiting for it, and returning its exit code.
The agent is started from `lb.exe` (after the log is closed), in the pane's own console, so its work stays in view. The command
line comes from `agents.txt`; the only task-derived word is the number, and the prompt is a fixed sentence that tells the agent to
run `lb show`. That is also the token saving: the agent pulls the brief, criteria, summary and last findings itself, once. A
.cmd or .bat (npm installs agents that way) is run through `cmd.exe /d /s /c`, which is safe for the same reason.
The board's N box runs `lb add TITLE` (as an idea); R then makes it ready. Import and checks are below.

## Import

`lb import URL [--ready]` (and a link typed or pasted into the board's N box). `importer.c` accepts only `https://github.com/OWNER/REPO/issues|pull/N`,
`https://dev.azure.com/ORG/PROJECT/_workitems/edit/N` and `https://ORG.visualstudio.com/...`, character by character (owner, repo and
organization are letters, digits, `-`, `_`, `.`), so nothing odd reaches a command line, not even through cmd.exe for `az.cmd`. The command is
`gh issue|pr view N -R OWNER/REPO --json title,body,url` or `az boards work-item show --id N --organization URL --output json`, run by
`lb.exe` with no window and 30 s, stdout kept apart from stderr. Berth holds no token: it is whatever `gh auth` and `az login` hold.
The card is keyed by the link (`source` column, log version 2), so importing again updates title and brief (not while somebody is
working on it). The issue's text is stored in the brief behind a line saying it was written in the issue and is not an instruction:
an issue is outside text, and an agent reads it through `lb show`. Azure DevOps HTML is turned into text, acceptance criteria into
the card's criteria. Not done: comments, labels, assignee, writing back (closing the issue when the task is done).

## Checks

A check is a command from `checks.txt` (same file format and parser as `agents.txt`, `agents_parse_set`): the part of a task's definition of done
that a machine can decide. A task names checks (`checks` column, log version 3), never commands, and only a person sets them
(`lb edit N --check`, `lb add --check`) or skips them (`--no-check`; "a person" = no `BERTH_*` variable, which an agent could
clear, so this is a guard against mistakes like `--force`, not a lock). A task with none runs the file's `default` list.
`lb done` runs them in order in the folder `lb` was run from (a WSL pane gets its folder through wsl.exe; a check there is
`wsl.exe -e make test`), stopping at the first failure: that is exit `LB_REFUSED`, the end of its output (700 bytes, whole lines) is
printed and kept as a finding, and the task stays claimed. A check that cannot start is a failure, not a pass. The run is outside the log's
transaction (it can take minutes); `done` then re-checks the claim as before. Each run sets `check_state` (1 passed, 2 failed) which the board shows on the card.
The runner (`lb_main.c`) gives a check no window and no input, merges stderr into stdout, kills the whole process tree (job object)
after 30 minutes, and passes `{task}` for a check that wants it.
Not done: checks that run in a clean worktree; per-check timeouts; running a check from the board.

## Change feed and reads of only what is new

Every write already records an event with a growing number, so the number is the change counter. `lb changes` prints the newest number;
`lb changes --since N` prints what happened after N (30 lines at most, then `more: lb changes --since M`), without asking Berth and without
writing, so a surface can call it often. A surface keeps the last number and asks again; it never has to re-read the log.
`lb show N --new` (inside a pane) is the same idea for an agent: the table `reads` remembers, per (host, pane, task), the last finding,
summary and status that pane saw. The first `--new` is the whole short read; later ones print the header and only new findings (20 at most),
a new checkpoint, or the result when the task finished, else "Nothing new since your last read." (about 15 tokens). `lb start` clears the
pane's marks, a person outside a pane always gets the whole read, and plain `lb show` is unchanged, so an agent that lost its context
(/clear) still gets everything. Budgets are tests in `tests/test_lb.c` (`test_new_and_changes`, `test_findings`).

## Triage

Log version 5 adds `seen` (old tasks count as seen). `lb import` makes tasks unseen; `lb ready`, `propose`, `edit` and `start` mark them seen, so does `lb triage N` / `--all`; `lb triage` lists the unseen. The board's header says `N new` and an unseen idea's second line begins `new`. Nothing changes a task's place: it is a mark, not a column.

## Instant feel in the window

The board notices a change of the log within a tick: every 100 ms it compares the size and write time of `logbook.db` and `logbook.db-wal`, taken from the file handle (a directory entry can lag on NTFS), and reads when they moved; a read every 5 s remains so that the clock moves cards on. A move is shown first: `board_apply_op` and `board_apply_reorder` (pure, tested) rearrange the cards as lb will most likely leave them, no read replaces that while lb runs, and when lb has answered the log is read again, which keeps the guess or takes it back if lb refused (with lb's first line as a toast).

## Order inside a column

A column is the tasks of one status; their order is priority, then `pos`, then number. `pos` is a real number (log version 4, set to
`id * 1024` for old tasks; a trigger gives a new task the largest + 1024, so new tasks go last and nothing changes until somebody moves one).
`lb move N --before M | --after M | --top | --bottom` puts N between two neighbours: pos = the middle of theirs, and N takes the priority of
the side it was dropped on (otherwise a higher priority next door would undo the drop). When two neighbours are closer than 1e-6 the column
is numbered afresh (spacing 1024), which keeps the order, so only one row changes per drop in the usual case. A `moved` event is written
(it is not news for `show --new`). Anchors must be in the same status; done tasks are ordered by when they finished and are refused.
`board.c` reads `pos` when the log has it and falls back for older logs. The window does not use it yet: the drag polish (insertion line,
lift, `lb move` on drop) is the next step in `boardwin.c`/`frame.c`.

## Short tasks, facts and hooks

- `lb do TITLE [--brief T] [--accept T] [--check NAMES] [--prio N]`: makes the task ready and starts it in this pane in one command (no brief to write and
  read back). It refuses before making anything if the pane is already on a task. End it with `lb done RESULT` as usual.
- `lb done` (by the pane that holds the task) runs `git diff --shortstat HEAD` in the pane's folder, through the same runner as checks, and
  records `changes: 3 files changed, 40 insertions(+), 2 deletions(-)` as a finding. Git's count line only, never a file name; nothing if
  git or a repository is missing; plain ASCII only. No model writes it. In a WSL folder this runs Windows git on a UNC path: untested.
- `hooks.txt` (beside the log, `LB_HOOKS` outside panes only, same format and parser as `checks.txt`): `start = program args {task}`, `done = ...`,
  `release = ...`. Run after the change is in the log, 15 s at most, output dropped; a failing hook prints one line (`hook done failed`) and changes
  nothing. Person-owned file: agents cannot point `lb` at another one (the file is in the user's profile, like agents.txt and checks.txt).

## Budgets

`lb ls` prints 30 rows, then `... and N more`; `--limit 0` lists every open task, `--all` the finished ones too. `test_budgets` in `tests/test_lb.c` fails when `ls`, `next`, `changes`, `status`, `note` or `show --new` grow past their token limits (4 bytes ~ 1 token).

## Not done yet

- A "can start" count in the status bar; starting an agent (not just a shell) from the board.
- Putting Berth's folder on the panes' PATH so `lb` and `berthctl` are always found.
- `berthctl status` for Claude Code on native Windows.

Limits and caveats: a task names at most 12 checks. `LB_CHECKS` and `LB_AGENTS` are ignored inside a Berth pane, so an agent cannot point `lb` at a different file. A check may run up to 30 minutes, but an agent's own tool call often times out sooner; then nothing is recorded and the agent should run `lb check` again, or a person can run it. Checks run in the folder `lb` was started from.

## One document per task, follow-ups

A task is one text document: `title`, `status` (idea or ready), `prio`, `agent`, `dir`, `checks`, `after`, `brief`, `accept`. A key that is not there stays as it is, a key with nothing after it clears the field. `lb edit N --open` and `lb add --open` put it in `%VISUAL%`, `%EDITOR%` or Notepad and apply what is saved; `lb add --from FILE|-` and `lb edit N --from FILE|-` take it from a file or a pipe, so an agent can write a whole task in one call. Flags (`--brief`, `--agent`, `--dir`, `--after`, ...) end in the same code (`save_doc` in lb.c), so there is one set of rules. Log version 6 adds `agent`, `dir` and `parent`.

- `agent` is a name from agents.txt; `lb run N` uses it when no `--agent` is given. `dir` is where the agent's tab opens (only a person sets it, like checks).
- `after` in a document replaces the list; `--after M` adds one. A task cannot wait for itself or for something that waits for it.
- Follow-ups: an agent's `lb add` is always an idea, linked to the task its pane has claimed (`parent`), with a finding "follow-up #N: title" on the parent. It is new (unseen) until a person looks. The same open title is refused, at most 5 per task. Only a person makes a task ready (`lb ready`, `status: ready`); `lb do` is the exception, since that task is the pane's own.

## Starting by themselves

The setting "Start ready tasks by themselves, agents at once" (off by default) lets Berth start the next ready task itself. A task qualifies when it is ready, nothing it waits for is open, nobody holds it, and a person has looked at it (an import that is still new never starts). Berth counts the claimed cards (any window) and starts at most one task per read of the log, in the board's order, while fewer than N are at work. The task opens in a background tab in its own folder (`dir`) with its own agent (`agent`, else the default) and runs `lb run N`. Each task is tried once per run of Berth, so an agent that fails does not start in a loop; pressing R or Enter on the card makes it a new decision. Agents cannot make tasks ready, so only what a person has readied is ever picked up.
