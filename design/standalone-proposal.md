# Standalone task board and agent management: general design proposal

Status: draft for refinement. OS-agnostic on purpose. Based on the current `lb` / board in Berth (PRs 13-23).

## 1. Goal

A task board plus agent management that anyone can drop into their own workflow, with or without Berth:
people and AI agents share one task log, see who is doing what, and finish work against checks.

Non-goals (for now): hosted service, accounts, replacing GitHub/Azure DevOps, a terminal emulator.

## 2. Principles

1. **One log is the truth.** A single local database (SQLite) of tasks, claims, findings and events. Every surface is a view over it.
2. **Everything else is a plug-in point.** Anything environment-specific sits behind a small, documented interface with a plain default.
3. **Files and commands, not services.** Config is plain text files; integrations are commands the person already has (`gh`, `az`, `git`). The tool holds no secrets.
4. **Agents are untrusted callers.** Commands that define "done" (checks, agents) come from the person, never from task or issue text.
5. **Token-cheap by default.** Compact reads, summaries, last-N findings; the agent pulls what it needs.
6. **Unknown is not dead.** Never release work because a probe failed.
7. **Instant by construction.** Every surface reads a local copy and shows the effect of an action at once; confirmation follows (section 12).
8. **Tokens are a budget the tool enforces.** Output size is designed and measured, not left to chance (section 13).
9. **Deterministic work is done by tools, not models.** Anything a script can decide or record is never left to an LLM (section 13).

## 3. Architecture (layers)

```
 Surfaces      CLI | local web board | terminal UI | Berth board | (editor/other later)
                 |        |
 Core          task log library + rules   (claims, deps, findings, checkpoints, checks)
                 |
 Adapters      Liveness | Status sink | Agent launcher | Importer | Check runner | Notifier
                 |
 Environment   OS, terminal host, agent CLIs, issue trackers
```

- **Core** is a portable library plus the `lb` CLI. It owns the schema, the rules, the compact output formats and the extension contract. No OS calls.
- **Adapters** are small and swappable. Each has a default and can be replaced by a command in a config file.
- **Surfaces** talk to the core only through the CLI or a local JSON interface (`lb ... --json`, later `lb serve`), so a surface never writes the database itself.

## 4. Core concepts

| Concept | Meaning |
| --- | --- |
| Task | Title, brief, criteria, state (idea, ready, doing, done), deps, priority, optional external link |
| Claim | One task held by one *worker* at a time; carries a liveness token |
| Worker | A person or an agent run; identified by an opaque id the environment supplies |
| Finding | Append-only note; a checkpoint summarizes earlier ones |
| Check | Named command from the person's config; `done` is refused until it passes |
| Event | Append-only history, used by surfaces to refresh |

## 5. Extension points (the contract to refine)

| Adapter | Job | Default | Examples |
| --- | --- | --- | --- |
| Identity | Who is the worker | env var `LB_WORKER` or pid + start time | Berth pane id, tmux pane, CI job id |
| Liveness | Is this claim's worker alive | process probe plus heartbeat timeout | `berthctl ls`, tmux, container API |
| Status sink | Show state next to the worker | print a line | Berth tab (OSC 7501), tmux status, desktop notification |
| Agent launcher | Start an agent on a task | `name = program args {prompt} {task}` in `agents.txt` | claude, codex, anything with a CLI |
| Importer | Bring tasks in | `gh`/`az` via allow-listed links | GitHub, Azure DevOps, Linear, Jira, plain files |
| Check runner | Run a definition of done | `checks.txt` commands | test, lint, build |
| Notifier | Tell the person | none | chat, email, push |

An adapter is either built in or an external command speaking a tiny line/JSON protocol, so people can write one in any language.

## 6. Surfaces

1. **CLI (`lb`)**: the primary interface for agents and scripts. Stable commands, `--json`, short default output.
2. **Local web board (`lb serve`)**: bound to localhost, read-first, moves via the same CLI commands. Works on any OS with a browser.
3. **Embedded boards**: Berth keeps its native board; others may embed or wrap the CLI.
4. **Hooks and skill text**: generated snippets (`lb hooks`, `lb skill`) that teach an agent product how to use the log.

## 7. Distribution

- One self-contained binary per OS, plus the config files beside it (or in a per-user config dir).
- No install step beyond putting it on PATH; no daemon required (claims are swept lazily on access).
- Versioned database schema with forward migration; a documented export (JSON) and import.
- MIT, with SQLite vendored.

## 8. Customization

- Config files: agents, checks, importers, liveness and status commands, board columns and labels.
- Per-project override file next to the repo, merged over the per-user one; person-owned only (never read from task text).
- Themes and column definitions for the board.
- Optional: a project column in the log to separate repos.

## 9. Security model (carry over from today)

- Config and checks are person-owned; agents cannot define commands.
- Imported text is stored fenced and labelled as untrusted.
- Importers allow-list link shapes character by character.
- Guards against agent mistakes (`--force`) are not locks; say so in the docs.
- The web board binds to localhost with a per-run token.

## 10. Phases (first draft; superseded by section 11)

1. **Decouple**: identity/liveness/status behind adapters; platform code isolated; `lb` runs without Berth. Berth becomes the first adapter set.
2. **Contract**: write the extension protocol and adapter docs; second adapter set (a generic process/heartbeat one).
3. **Local web board** read-only, then moves.
4. **Packaging and cross-OS builds**, CI, release artifacts.
5. **Ecosystem**: more importers, notifiers, editor integrations, based on demand.

## 11. Revised phases (after the reviews in sections 14 to 16; supersedes everything before)

1. Decouple: host, agent and hook adapters; change counter, per-worker read cursors, file watch on the log.
2. Token and determinism layer: compact formats, two tiers, deltas, auto-captured facts, `lb do`, hooks, budgets in CI.
3. Local web board with optimistic updates and the command menu; measure the 50 ms budget on each OS.
4. Contract docs, a second host (generic process/heartbeat), packaging and cross-OS CI.
5. Only if measurements demand it: the on-demand helper service. Then ecosystem.

## 12. What we take from Linear

| Idea | What it means here |
| --- | --- |
| Local-first sync engine | Every change gets a monotonically growing **change id** (the event id we already have, made the contract). Surfaces keep a copy and ask "changes since N". |
| Optimistic updates | A surface applies a move at once, then reconciles with the result of the CLI command; on refusal it rolls back and shows the reason. |
| Triage inbox | Imports land in a **Triage** state first; a person promotes them to Ideas or Ready. Keeps imports from flooding the board. |
| Manual order | Fractional sort keys per column, so dragging within a column rewrites one row. |
| Keyboard first, one command menu | Every action reachable from one searchable command menu; shortcuts shown there. |
| Few settings, strong defaults | Resist options; move variation into the adapter files. |
| Skip | Cycles, projects, roadmaps, teams: planning features that fight "small and fast". |

## 13. Making the goal concrete

**Instant feel**
- Reads come from a local copy; no network and no model in the path of any board action.
- Latency budget: a board action shows its effect in under 50 ms, a plain `lb` read finishes in under 100 ms (measured in CI).
- Replace polling with a change feed: file watch on the log or a tiny optional local daemon; the CLI works without it.

**Token optimization**
- Every read command has tiers: `brief` (id, state, one line), `resume` (summary + last findings), `full`. The default is the smallest that works.
- **Per-worker read cursor**: "what changed since you last looked" returns only the delta, so a long task costs the same to resume on day 1 and day 30.
- Compact line formats instead of prose or JSON for agents (JSON is for programs); stable short ids; no decoration.
- Output is stable and prefix-friendly so model caches hit; instructions are fixed text, not regenerated.
- Check and command output is reduced to the failure lines by deterministic parsers, never pasted whole.
- Every command can print its token cost (`--tokens`); CI fails when a command's output grows past its budget.
- Optional cost ledger: agents or hooks report tokens used per task, so the board can show where budget goes.

**Deterministic tooling**
- Hooks on state changes (`on start`, `on blocked`, `on done`) run person-owned commands.
- **Auto-captured facts**: files touched, diff stat, test results and durations are recorded by `lb` itself, with no model writing them.
- Typed findings (decision, blocker, result, file) so later reads can filter without a model summarizing.
- `lb do "title"`: one command to create, claim and run a short task, finishing on exit code; no ceremony.
- Recipes: named multi-step command lists (branch, build, test) executed by the tool, with the model only asked for the judgment steps.
- State changes follow a fixed table; a refusal always names the rule and the next command to run.

**Short and long tasks**
- Short: `lb do`, no brief required, auto-done on a passing check, minimal log noise.
- Long: leases with heartbeats, checkpoints, handoff between agents, subtasks and deps, "quiet for N minutes" signals, resume from the cursor.
- Parallel work: optional worktree or path claims per task so agents don't collide on files.

## 14. Re-review: does the proposal achieve the goal?

Honest verdict: the first draft had the right bones (one log, adapters, no secrets, claims) but only partly met the goal. Gaps found and where fixed:

| Gap | Why it mattered | Fix |
| --- | --- | --- |
| "No daemon" and 1.5 s polling | Cannot feel instant | Change ids, optimistic UI, optional daemon; CLI stays daemon-free (12, 13) |
| Token savings were a principle, not a mechanism | Easy to regress | Tiers, read cursors, budgets in CI, `--tokens` (13) |
| Determinism limited to checks | Models still do bookkeeping | Hooks, auto-captured facts, typed findings, recipes (13) |
| No short-task path | Ceremony kills small tasks | `lb do` (13) |
| Long-run handling thin | Context resets lose state | Leases, checkpoints, handoff, cursors (13) |
| No file-collision story | Parallel agents clobber each other | Worktree and path claims (13) |
| No cost visibility | Cannot optimize tokens | Cost ledger (13) |

Still unresolved: whether the optional daemon is worth its complexity versus file watching, how to measure "instant" on each OS, and how typed findings stay simple enough that agents use them reliably.

## 15. The background service: pros and cons

Pros: pushes changes (a few ms instead of up to 1.5 s polling), one writer (no lock contention, no WSL file problem), faster claim sweeps, hot cache, a place for hooks and schedules, thin and cheaper CLI calls.
Cons: lifecycle (start, find, upgrade, stale sockets), a permanent same-user attack surface, two code paths to test, a new way for the whole tool to feel broken, autostart and trust issues on locked-down machines, idle resource use, little gain with one or two agents.

**Decision: no service in the first releases.** Do the cheap parts first: change counter, read cursors, optimistic updates and a file watch on the log. Measure against the 50 ms budget on each OS. A service is added only if that fails or if hooks need something running, and then as an on-demand helper that exits when idle, with the same database and rules and no state of its own. It is never required.

## 16. Simplification pass

Test applied to every item: does it serve instant feel, token saving, integration or a beautiful app, in the simplest form that works? Items that failed, and what replaces them:

| Was | Problem | Now |
| --- | --- | --- |
| Seven adapter types | Specialised and too many to document well | **Three**: *host* (identity + liveness + status, one script or built-in), *agent* (launcher), *hook* (a command run on an event). Importers, notifiers and check runners are hooks or plain commands |
| JSON/line protocol for adapters | A protocol to design and version | An adapter is a command that reads arguments and prints lines; exit code is the answer |
| Typed findings | Agents will use types badly; schema to maintain | Free text with optional `#tag`; auto-captured facts cover the deterministic part |
| Recipes | A workflow language in disguise | Dropped: checks plus hooks already do it |
| Cost ledger | Needs agent cooperation; unreliable | Deferred: one optional `tokens` number a hook may set |
| Worktree and path claims | Deep git integration | Deferred: ship a convention (one worktree per task, `lb do --worktree`) before any enforcement |
| Per-project override file | A second config layer | Deferred; one per-user file, plus a folder file only if asked for |
| Board themes | Not a goal | Dropped: one carefully designed look |
| Triage as a new state | Another column and rule | A flag on Ideas ("new, unseen") shown as a count; promoting clears it |
| Three read tiers | Choice costs tokens too | **Two**: `brief` and `resume`; `show --all` stays as the escape hatch |
| Leases and heartbeats as a feature | Liveness already exists | A host's own probe; heartbeat timeout is only the fallback host |
| Optional daemon | See section 15 | Deferred behind measurements |
| Two surfaces to build (web and native) | Double the polish work | **One** first: the local web board, built to look native; Berth's board stays as is |

Kept because they carry the goals: one log, change ids and cursors (instant and tokens), compact output with budgets in CI, auto-captured facts, `lb do`, checks, optimistic updates, keyboard-first command menu.

## 17. A beautiful application

- One opinionated look: calm, dense but legible, real typography, no chrome that isn't information.
- Motion only where it explains: a card moving, a state changing. Everything under 150 ms and interruptible.
- The command menu is the front door; every action has a visible shortcut.
- States are readable at a glance: who is working, who is stuck, what can start. Colour is never the only signal.
- Empty states teach the next command. Errors say the rule and the next step.
- Beauty is tested like the budgets: screenshot reviews per release, and a check that no action takes more than one keystroke more than it needs.

## 18. Open questions

- Who is the first outside user, and on which OS and terminal?
- Is a heartbeat-only liveness acceptable, given crashed agents keep claims until timeout (mitigated by `--takeover`)?
- One global log or per project by default?
- Should the board be allowed to launch agents itself on the standalone path, or only show commands to run?
- Name and branding if it separates from Berth.
- How much of the Berth board's rules (`boardcols.c`) should be shared rather than re-implemented for the web board?

## 19. What to build in Berth first (testbed)

Independent distribution is the last step. Berth already has the log, board and agents, so most of the proposal can be proven there, in this order:

| Proposal part | In Berth, first | Needs | Proves |
| --- | --- | --- | --- |
| Change counter on the log | Use the existing event id as the contract; `lb changes --since N` | `lb.c` (small) | one feed for every surface |
| Per-worker read cursor | `lb show` returns only what changed since this pane's last read | `lb.c`, schema bump | token saving on long tasks; measure tokens per resume on real work |
| Two read tiers and `--tokens` budgets | Tests that fail when output grows | `lb.c`, tests | the budget mechanism |
| File watch instead of 1.5 s polling | `boardwin.c` waits on the log's change notification | `boardwin.c` | the 50 ms feel, on Windows |
| Optimistic board moves | Show the move at once, roll back on refusal (the prototype does this) | `boardwin.c` | instant feel |
| Auto-captured facts | `lb done` records files touched and diff stat | `lb_main.c` | deterministic tooling |
| `lb do "title"` | create, claim, run and finish a short task in one command | `lb.c`, `lb_main.c` | short-task path |
| Hooks on state changes | `hooks.txt` beside `checks.txt` | `lb_main.c`, `agents.c` | the hook adapter |
| Triage flag, command menu | board and palette | `boardwin.c`, `palette.c` | keyboard-first feel |
| Host adapter | split berthctl liveness and OSC 7501 behind one interface | `lb.c`, `lb_main.c` | the decoupling needed for standalone |

Not in Berth: the web board (it is its own surface; prototype in `prototypes/taskboard-web/`), packaging and cross-OS builds, a second host.
All of the "needs" files are the ones another thread is editing, so these steps wait until that work lands or are done in that thread.
Suggested first slice: change counter + read cursor + token budget tests. It is small, changes no UI, and answers the token question with real numbers.
