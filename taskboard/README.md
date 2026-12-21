# taskboard: the task log core as a library

The part of Berth that tracks tasks for people and agents, without the terminal. It is plain C11 plus
the vendored SQLite, so a host program (Berth, a todo app, a script runner) can take it alone.

## What is in it

| File (in `../src`) | Job |
|---|---|
| `lb.c`, `lb.h` | the whole task log: add, start, done, move, import, checks, changes feed. One entry point, `lb_run(argc, argv, env, out, err)` |
| `lb_live.c` | reads a host's "which panes are alive" answer (Berth's `berthctl ls --json` shape) |
| `agents.c`, `importer.c` | `agents.txt` rules; GitHub / Azure DevOps issue import through the person's own `gh` / `az` |
| `board.c`, `board.h` | read-only list of the tasks for a board (`board_load`, `board_detail`, `board_launch_info`) |

`tests/layering.py` fails if one of these includes anything else of Berth (CORE rule), so the boundary
stays true.

Not in the core: `boardcols.c` (columns, drag rules; needs only `Box` from `layout.h`, so it can follow
the core with that one type), `boardwin.c` (the window), `lb_main.c` (the Windows host).

## The seam: `LbEnv`

Everything the outside world decides comes in through `LbEnv` (see `lb.h`): where the log is, who is
asking (host, session, pane), the clock, which panes are alive, how to run a check or `git`/`gh`, how to
open an editor or launch an agent, where status bytes go. Leave a hook NULL and that feature says it is
not available; nothing else breaks. Liveness NULL means "unknown", and unknown is never dead, so no claim
is released by mistake.

## Build and try

    make -C taskboard check     # core tests (346 checks) and a smoke test of the generic host
    taskboard/build/lb add "write the docs" --ready

`host_posix.c` is a complete host for Linux and macOS: log in `$XDG_DATA_HOME/taskboard` (or `LB_DB`),
checks/hooks/agents files beside it, real process runner with a timeout. It has no liveness, status
bytes, editor or agent launch yet; those are the host adapter's job (HANDOFF.md, step 10).
The Windows host is `src/lb_main.c`.

## Taking it into another program

Two ways, both work today:

1. Link `libtaskboard.a` and call `lb_run` with your own `LbEnv` and a `FILE*` for output. Every command
   is a function call and its text answer is the contract (short, token-budgeted; tested).
   From a language with a C FFI (Odin's `foreign import`, Rust, Go cgo), `lb_run`, `LbEnv` and
   `board_load` are the whole surface: plain structs, no allocation handed back, no threads.
2. Run the `lb` binary and read its output. Same behaviour, no FFI; start-up is a few milliseconds.

Open boundaries to settle with the embedder: the log schema is versioned (`PRAGMA user_version`) and
lb migrates it forward only, so an app that also writes the file must go through lb; claims are keyed by
(session, host, pane), which a non-terminal host maps to its own worker ids; environment names are still
`BERTH_HOST`, `BERTH_PANE`, `BERTH_SESSION` (rename or alias them when the second host arrives).
