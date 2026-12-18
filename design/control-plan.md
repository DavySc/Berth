# Control interface: detailed plan

Status: plan, nothing implemented. Follows `design/rex-lessons.md`.
Target: Tier 1. Priorities: bug minimization, then performance. Windows x64, C11.

## 0. Facts about the current code this plan rests on

(read from `src/session.c`, `host.c`, `wire.h`, `link.h`, `client.c` on main)

- `session.c` is a pure state machine with one `view` connection (the window). Any
  other connection may only send `HELLO`; anything else makes `session_frame` hang it up.
  `tests/sim.c` tries hundreds of thousands of orders against it. The new work must keep
  that purity and extend the simulator, not bypass it.
- The host owns one libghostty terminal per pane (`Pane.term`), so it already has the
  screen and scrollback of every pane. Capture needs no window.
- The host does not know tabs or layouts. `MSG_LAYOUT` is opaque text from the window.
  Pane ids are chosen by the window (`MSG_NEW` carries the id; `WELCOME.next_id` tells it
  the next free one). So "create a pane" from outside is not a host-only feature
  (see phase 6).
- `WELCOME` and `HELLO` fixed layouts "must never change" (`wire.h`). A new purpose value
  and reuse of existing fields are allowed; new fields are not.
- One host per window, sessions named `1..8` (`client.c`, `SESSIONS`). A control client
  must therefore name or find a session.
- `pty.c` does not build an environment block today; children inherit the host's.
- Pipe security: DACL for the account only, remote refused, owner checked by the client;
  elevated berth uses separate names (NOTES.md).
- Unverified, to confirm in the phase 1 spike: that `ghostty_formatter_terminal_new` can
  emit scrollback plus screen as text and as VT; that a key encoder can be primed from a
  terminal's modes (the header search found `ghostty_paste_encode`, not an encoder-from-terminal call).

## 1. Decisions to make before coding

| # | Decision | Recommendation |
| - | --- | --- |
| D1 | Is control on by default? Any same-user process could read every pane and type into shells. That already equals "run code as you", but it is new surface. | On by default, setting `control = off` to disable, documented in a threat model. Owner decides. |
| D2 | Version handshake without changing HELLO/WELCOME layout | `HELLO.protocol` carries the control revision wanted; for control, `WELCOME.protocol` = host's highest control revision and `WELCOME.next_id` = lowest it supports. `WIRE_PROTOCOL` (window) stays 2 until phase 6. |
| D3 | JSON output for the CLI | The CLI may print JSON (writing needs no parser). Nothing ever parses JSON. |
| D4 | Does a control client see output continuously? | No. Only requests, and events (no output bytes). Output is read with `capture`. Keeps the slow-reader problem to one small queue. |

## 2. Wire additions (pure C, `wire.h`/`wire.c`)

New purpose `HELLO_CONTROL` (value 2). New message types, all fixed binary layouts:

| Type | Direction | Payload |
| --- | --- | --- |
| `CTL_LIST` | c to h | none |
| `CTL_LISTED` | h to c | revision u64, count, then per pane: id, cols, rows, exited, exit code, busy, status summary, title (UTF-8) |
| `CTL_CAPTURE` | c to h | id, format (text, vt), max lines, flags (trim, scrollback) |
| `CTL_DATA` / `CTL_DATA_END` | h to c | chunks of at most 256 KiB, then an end marker with total length |
| `CTL_SEND` | c to h | id; bytes (literal, 2 MiB max) |
| `CTL_KEY` | c to h | id; key code, modifiers, event type. The host encodes using the pane's own terminal modes |
| `CTL_PASTE` | c to h | id; text. Host applies bracketed paste per the pane's mode |
| `CTL_WAIT` | c to h | id, timeout ms (0: forever) |
| `CTL_WAITED` | h to c | id, outcome (exited, timeout, gone), exit code |
| `CTL_KILL` | c to h | id |
| `CTL_WATCH` / `CTL_UNWATCH` | c to h | event mask |
| `CTL_EVENT` | h to c | revision u64, kind, pane id, value |
| `CTL_RESULT` | h to c | request tag, status (ok, no such pane, too big, busy, refused, limit) |

Every request carries a u32 tag echoed in its reply, so replies can interleave with events.
Limits in `limits.h`: `CTL_CONNS 4`, `CTL_WAITS_PER_CONN 16`, request max 2 MiB, capture max
64 MiB (matches scrollback), event queue per connection 256 KiB.
Each new message gets: encode, parse, round-trip test, and a branch in `tests/fuzz_wire.c`.
Rule kept: a parsed message re-encodes to the same bytes.

## 3. Session changes (pure C, `session.c`)

- Connection roles: none, view, control. `hello()` routes `HELLO_CONTROL` to a new
  `control_attach()` instead of the view path. At most `CTL_CONNS` controls; the view
  invariant ("at most one view") is untouched.
- Control requests are handled in `session_frame` by a new `control_request()`; a control
  connection sending a window message, or a window sending a control message, is dropped
  exactly like any malformed frame today.
- State added: `revision` (u64, incremented on pane added, removed, exited, title change,
  status change), a wait table (conn, pane, tag, deadline), a watch mask per control.
- Timeouts: the session has no clock by design. Add `io.now_ms()` and `session_tick(now)`;
  the simulator drives a fake clock. Waits expire only in `session_tick`.
- Capture: formatter over `Pane.term`, chunked through `io.send`. Memory: one capture at a
  time per connection; a second request while one is streaming gets "busy".
- Input from control goes through the same `io.input` the window uses. Interleaving with the
  window's typing is per message, never per byte; document it.
- Slow control: if a control's queue exceeds its cap with no progress for 10 s it is
  hung up; a control can never slow a program (unlike the window, which does by design).
- Invariants added to the header comment: events per control are in revision order with no
  gaps while it stays connected; a wait fires exactly once; control never changes what the
  window is sent.

## 4. Host changes (`host.c`, Windows)

- Accept path already creates `Conn`s; connection 17+ refused as today. No new threads.
- `io.now_ms` from `GetTickCount64`; a 250 ms timer posts `EV_TICK` into the inbox.
- Per-pane environment: build an environment block for `CreateProcess` with
  `BERTH_PANE=<id>`, `BERTH_SESSION=<name>` added (and `TERM` handling unchanged).
  Needs a look at `pty.c` first; values are validated (`link_session_ok`).
- Setting `control` (`on`/`off`) in `settings.c`; off means `HELLO_CONTROL` is refused.

## 5. CLI (`berth.exe ctl ...`, same exe)

`berth.exe ctl [--session N] ls | capture ID | send ID TEXT | key ID NAME | paste ID | wait ID | kill ID | events | version`

- No `--session`: try sessions 1..8, as `client_kill` does; if exactly one answers, use it;
  if several, list them and exit 2.
- `ls`, `capture`, `events` accept `--json`. Exit codes: 0 ok, 1 command failed or pane
  gone, 2 usage, 3 no host, 4 refused (control off), and for `wait` the child's exit code
  with a distinct "timeout" code; documented in one table.
- One command table drives `--help`, the parser, and `berth.exe skill show` (the guide
  for agents), so the three cannot drift. A test fails if a command lacks help text.
- The CLI needs no window and no GPU: it must start in under 50 ms (measure).

## 6. Window-visible panes (separate, later)

Creating a pane from `ctl new` needs the window to place it in a tab, which means a new
host to window message (announce pane) and a layout rule for panes the window did not
create (`workspace_reconcile` is the likely hook; unread). That changes the window
protocol, so `WIRE_PROTOCOL` becomes 3 and the old-host rule in `wire.h` applies.
Plan it only after phases 1 to 5 are merged and measured.

## 7. Phases, each its own PR

| Phase | Content | Verifiable here (Linux) | Needs Windows |
| --- | --- | --- | --- |
| C1 | Spike: formatter capture and key encoding against a libghostty terminal, plus timings (capture of 64 MiB scrollback, key encode). Report only. | yes | no |
| C2 | `wire`: messages, limits, tests, fuzz | yes (pure C, zig/gcc) | `build.bat check` for the gate |
| C3 | `session`: roles, requests, revision, waits, events, tick, plus simulator extension | yes (sim is pure) | gate |
| C4 | `host`: tick, env vars, setting, accept | no | yes |
| C5 | CLI and `skill show`, docs, `tests/sessions.py` end-to-end | partly | yes |
| C6 | Measurements recorded in `MEASUREMENTS.md` | no | yes |
| C7 | Window-visible panes (section 6) | no | yes |

C1 to C3 can start now and be reviewed without Windows; they are the bulk of the risk.

## 8. Tests

- Wire: per-message round trip; truncated, overlong and wrong-type payloads rejected;
  fuzz target extended; corpus seeds added.
- Simulator (`tests/sim.c`), new random operations: open and close controls, list,
  capture, send, key, wait with fake clock, kill, watch. Properties checked after every step:
  1. the window's copies equal the host's terminals (existing property) while controls act;
  2. `LISTED` equals the real pane set;
  3. `capture` text equals the same formatter run on the sim's reference terminal;
  4. each wait gets exactly one answer: exited, timeout or gone;
  5. event revisions per control strictly increase by one;
  6. a stalled control is dropped without changing anything sent to the window;
  7. limits hold: no more than `CTL_CONNS`, `CTL_WAITS_PER_CONN`.
- Directed tests for each status code and for refusal when control is off.
- Windows end-to-end (`tests/sessions.py`): start a shell, `send` an echo, `capture` and
  compare, `wait` for exit with a code, kill, events order, control while a flood runs.
- Sanitizers: the unit stage already runs ASan; the new tests join it.

## 9. Measurements to take (all unrun; none of these numbers exist yet)

- `ctl ls` and `ctl send` round-trip latency (median and p99, 1000 runs).
- `ctl capture` time and peak memory with 1 MiB, 16 MiB and 64 MiB of scrollback.
- Output throughput of a flooded pane with 0, 1 and 4 controls attached and watching
  (budget: 0 controls costs nothing measurable; one branch on the output path).
- CLI start-to-first-byte time.

## 10. Threat model (to write as `design/control-threat-model.md` in C2)

Assets: pane contents, the ability to type into a shell. Attackers: another process of the
same user at the same integrity level (can already run code as the user, so control adds
convenience, not capability); a lower-integrity or other-user process (must be refused by
the pipe DACL and mandatory label: test with a low-integrity process and a second account);
a malicious program inside a pane (cannot reach the control pipe unless it can open the
pipe, same as any process of the user; `BERTH_SESSION` helps it find it, so the doc says
so). Mitigations: setting to turn it off, DACL, size and count limits, no output streaming,
every parse path fuzzed. Residual: same-user processes. OSC 7577 resume uses its own
MAC token and is unaffected, but its threat model must be written alongside.

## 11. Risks

- The simulator's world model must grow a control role without making it slower or
  flakier: keep controls to a small array and the clock fake.
- Capture of huge scrollback allocates a lot: stream in chunks from the formatter if it
  allows, else cap and report "too big".
- Key encoding from terminal state may not be exposed by the C API (unverified); fallback
  is the window's existing key tables moved into a pure module.
- Anything that works on the Linux build of the pure modules may still fail under MSVC
  `/W4 /WX`; the gate is `build.bat check` on Windows.
