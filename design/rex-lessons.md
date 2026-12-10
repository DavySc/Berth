# What Berth takes from Rex, and what it leaves

Rex 1.0.1 (commit fd6318a, API revision 31) is a closed-source Go multiplexer. This
note is based on its `--help` output, its embedded module list, and a local Linux
server run in a sandbox (unix socket only, Tailscale off). No source was read.
Anything about its internals is inferred, and marked as such.

## What was measured (Linux, one run each, not a benchmark)

| Check | Result |
| --- | --- |
| CLI call overhead (`api call server.version`, 20 calls) | about 30 ms each, including process start |
| 200 MB of output through one block, then a request | server answered in 38 ms |
| `kill -9` the server, restart on the same state dir | sessions and labels come back; **the programs do not**: the shell was new and an exported variable was gone |
| Graceful `server stop`, restart | same: layout restored, new shells |
| `rex events --json` | one JSON object per event: `session_created`, `window_closed`, `block_closed`, `session_view_changed` (with a revision) |

So Rex persists layout, not processes. Berth's host already keeps live programs
across a closed window, which Rex's restart does not. Neither survives the host dying.

## Adopt (small, local, typed, testable)

1. **A control API on the existing host pipe.** Rex's agents work because anything can
   list, read, type into and wait on a pane. Berth adds the same few verbs, binary
   framed like the rest of the wire protocol (no JSON parser to own):
   `list`, `capture` (text; VT later), `send` (text, keys, paste), `wait`
   (exit status), `kill`. Same-account pipe only.
2. **An event stream** with a monotonically increasing revision, so a client that
   missed events can tell and re-list (Rex's `session_view_changed.revision`).
3. **Stable IDs and a "who am I" environment variable** (Rex sets `REX_BLOCK`).
   Berth sets `BERTH_PANE` and `BERTH_SESSION` in every child, so a program or an
   agent can address its own pane.
4. **A supported-range API version** (Rex: "revision 31, supports 0 to 31") instead
   of one number: an older window can talk to a newer host.
5. **Resource limits with refusal**: max sessions, panes, windows (Rex defaults 64).
   Berth has `PANE_ID_MAX`; make the other limits explicit and tested.
6. **Scrollback cap stated in the docs** (Rex: about 64 MiB).
7. **`wait` returning the child's exit status**, and `--keep-open` after exit.
8. **A short "how to drive Berth" guide for agents** (`berth skill show`), generated
   from the binary so it cannot drift.

## Adapt later

- Saving layout to disk so a reboot restores tabs (Rex does this; programs are restarted).
  Interacts with OSC 7577 resume: design them together, do not build one first.
- A config file. Rex uses Lua; Berth should keep its plain settings file.

## Leave out (conflicts with bug minimization and a small trusted base)

SSH server and client, SFTP and `cp`, port forwarding, embedded Tailscale, login
server, PAM, pairing, remote hosts, Lua scripting, plugin blocks, an HTTP/WebSocket
listener. Each is a large attack surface; Berth's host is a local, same-account pipe
and should stay that.

## Order

1. Wire: add the verbs and event messages to `wire.h`; encode/decode and fuzz them (pure C, Linux-testable).
2. Host: handle them, with the same slow-reader and size rules as today.
3. A small `berth ctl` CLI mode on the same exe (`berth.exe ctl ls|capture|send|wait`).
4. Env vars, limits, version range, docs.
Each step is its own PR, gated by `build.bat check` on Windows.

## Not verified

Rex's behaviour on slow or stuck clients, its terminal correctness, and its
performance beyond the single checks above.
