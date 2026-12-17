# OSC 7577: signed resume

Berth's sessions die with the host process: a reboot or a sign-out ends
everything. This feature makes a session come back: while programs run, the
host keeps a signed resume record per pane (the Program Resume Protocol,
OSC 7577) and the pane's provenance, saves the session to disk as it changes,
and a host that starts fresh restores it. Programs restart from their recorded
command; scrollback, tabs, titles and layout come back with them. That is the
honest scope: a process cannot survive its own death, so "resume" means
restart-with-recorded-command, exactly what a window close and reopen already
does for the terminal state.

## The protocol

Superlogical's Program Resume Protocol (rex docs, `build/program-resume`),
the same vendor as OSC 7501 which berth already implements. berth follows the
spec verbatim; the decisions above it are recorded in NOTES.md ("Decisions
about what comes next") and its bar is the house rule: signature and trust
checks are not weakened for convenience, and it gets a fuzz target and tests.

- A program reports `OSC 7577;key=value(:key=value)*:mac=<64 hex> ST|BEL`.
  Required: `pid`, `time` (Unix seconds), `mac` last. Exactly one of `argv`
  (base64 elements, comma-joined, first element a bare name or an absolute
  path) and `clear=1`. Optional: `cwd` (base64, absolute), `need`.
- The mac is SHA-256 of the body before the final `:mac=`, one `:`, and the
  pane's token. Secret-suffix, not HMAC — sound with a high-entropy token,
  and token-last so a known mac cannot be extended.
- The terminal sets a fresh `OSC7577_TOKEN` (22-64 chars, CSPRNG) in the
  environment of the first process of each pane, and nowhere else; a token
  in berth's own environment is struck, never passed on.
- The mac is verified before any other key is decoded. A bad mac or a time
  outside the window (60 s either side of the wall clock, never earlier than
  the last accepted report for the same pid) changes nothing at all.
- Owner decisions on the berth side: every pane restores (recorded panes via
  argv/cwd; unrecorded via the command line and folder the window gave, which
  the host now keeps); restore is automatic when no live host holds the pipe.

## Where the work stands

On branch `resume`, green at every commit (`build.bat test`; fuzz stage green
including the new target):

1. **Done — the hash.** `src/sha256.c`: FIPS 180-4 as a pure module, pinned
   by the test vectors and a streaming-vs-one-shot sweep.
2. **Done — the grammar.** `src/resume.c`: `resume_parse`/`resume_mac_ok`.
   Strict: unknown keys pass by, everything malformed is refused, the mac is
   checked first and a nibble at a time. `tests/test_resume.c` (1367 checks)
   walks every single-bit flip of a valid report: none is accepted.
   `tests/fuzz_resume.c` drives the same parser (200k inputs in the fuzz
   stage).
3. **Done — the report path.** libghostty-vt 1.0.3 does not know 7577, so it
   arrives through `GHOSTTY_TERMINAL_OPT_UNKNOWN_SEQUENCE` (36) +
   `OPT_UNKNOWN_MAX_BYTES` (37): `term.c` hands every unknown OSC to the
   `TermWatch`'s owner (content, which terminator, truncated); `session.c`
   applies the rules above and keeps a `ResumeRecord` per pane, plus the
   pane's `cmdline`/`folder`/`token` — provenance the host never kept
   before. `pty.c` builds the first process's environment with
   `CreateEnvironmentBlock` + the token (or the strike of an inherited one);
   `host.c` generates tokens with `BCryptGenRandom` and feeds the wall clock
   via `session_wall`. The conformance tables gained `expect unknown`
   (7 cases in `tests/conformance/osc.txt`), and `tests/test_control.c`
   checks the host's report rules with a fake io (8 cases).

## What remains

4. **The saved session.** `src/store.c` (pure, the `workspace.c` pattern:
   format returns the needed size or 0, parse is strict and leaves an empty
   store on corruption): magic `berth-resume 1`, `WIRE_PROTOCOL`, the
   libghostty version string (a mismatch refuses restore — the snapshot
   fidelity rule, fail loud), session name, `next_id`, the layout text, and
   per pane: id, cols/rows, cmdline, folder, the token, the record if any,
   the snapshot (`ghostty_snapshot_encode_alloc`, the bytes `attach_next`
   already sends). Then `session_save`/`session_restore` on the state machine:
   restore decodes each snapshot with `mirror_decode`, installs callbacks,
   adopts the record and meta, and spawns — recorded panes from argv/cwd,
   unrecorded from cmdline/folder, `clear=1` panes as empty shells in place.
   `sim.c` gains a SAVE/RESUME property (save at a random point, fresh
   session, restore, per-pane digest equality under the twins discipline,
   no exited pane resurrects, HOME/CAUGHTUP still hold) and 7577 sequences
   in its `bits[]` table.
5. **The wiring.** `host.c` on startup: after `link_listen` succeeds, read
   `%APPDATA%\berth\sessions\<session>.resume`, `store_parse`,
   `session_restore`; corrupt or mismatched starts clean, loudly. The tick
   saves when dirty and ≥10 s passed, plus a final save on `session_quit`
   (the host is detached: no `WM_ENDSESSION`; a reboot kills it mid-flight,
   which is why saving is periodic, not end-of-life). Write with the
   `save_config` pattern: temp file + `MoveFileExW(REPLACE_EXISTING)`.
   `sessions.py` gains `t_resume`: a PowerShell pane reads
   `$env:OSC7577_TOKEN`, signs a real report (python hashlib), `--kill`,
   a fresh host restores — tabs, titles, scrollback, program running, token
   present; a tampered file starts clean; `clear=1` restores state without
   the program. No test today restarts a host after `--kill`; this writes
   that pattern.
6. **Docs.** This file grows the threat model (program bytes untrusted and
   fuzzed; the disk file is same-user-trusted exactly like the pipe —
   `control-plan.md` §10's line carried over; corruption refused loudly).
   README's Sessions table gains the reboot row and the "Not here yet" line
   comes out; NOTES.md records what was tested and the honest limits
   (programs restart rather than continue; selection, palette and focus
   history do not persist; restore pins the libghostty version).

## Notes for whoever picks this up

- The unknown-sequence callback runs inside `ghostty_terminal_vt_write` and
  must not call back into the terminal; the report handler follows that rule.
- `ResumeReport` is built in shared scratch — one report at a time, said in
  the header. The record kept on the pane is copied out.
- The spec's minimum sizes (2048-byte total, 64 argv elements) are what berth
  must accept at least; the parser's caps are in `src/resume.h` and can be
  widened without touching the wire format.
- `session_tick` stays monotonic-only; the wall clock has its own
  `session_wall` so no existing test had to change its clock arithmetic.
- Merge to main only with the full `build.bat check` green (all eight stages,
  both builds, `/analyze` clean). Nothing reaches origin without the owner
  saying so — this branch was pushed at the owner's request, mid-build, so a
  cloud session can continue from it.
