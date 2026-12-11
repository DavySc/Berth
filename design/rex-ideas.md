# Rex ideas beyond the control API: one short design each

Companion to `rex-lessons.md`. Source: strings of the Rex 1.0.0 macOS binaries
(API changelog, settings text, action list); nothing was run and no source was read.
**Nothing here is decided.** Each item ends with the question to confirm.
Checked against Berth at main: tab rename already exists (`ACT_RENAME_TAB`), there
are no floating panes, `MAX_PANES` is 64, `TERM_PROMPT` fires on OSC 133 prompt start.

## 1. Jump to previous/next prompt
- **Why**: Rex `prompt.previous/next`; COMPARISON.md lists it as a gap.
- **Design**: new `ACT_PROMPT_PREV/NEXT` in `actions.h`. libghostty marks rows
  (`GHOSTTY_ROW_SEMANTIC_PROMPT`), so scan rows from the viewport top in the
  direction asked, find the nearest prompt row, scroll so it is the top row. No new
  state. Pure function `prompt_row_find(screen, from, dir)` so it is unit-testable
  with canned OSC 133 input. No marks (shell without integration): do nothing, flash
  the info line "no prompt marks".
- **Keys**: copy mode first (`[[` / `]]`), plus global Ctrl+Shift+Up/Down.
- **Confirm**: are those keys OK? Scan cost on 100k-row scrollback is fine (rows are flagged).

## 2. Pane `modes` query
- **Why**: Rex `modes` reports screen (primary/alternate) and modes (mouse, bracketed paste...).
  Agents learn "vim is running" without scraping.
- **Design**: part of the control API (step 1 of rex-lessons). Host already runs the
  terminal (`modes.c`); add verb `modes` returning `{alt_screen, mouse, bracketed_paste,
  app_cursor, kitty_kbd_flags}` as fixed binary fields. Must not wake or change anything.
- **Confirm**: ship with `capture`, same PR as the verbs? (I suggest yes.)

## 3. Undo close
- **Why**: Rex `undo_close` reopens the last closed pane/tab.
- **Design**: a window-side ring of the last 5 closed items. A closed pane cannot
  bring its process back, so undo means "same folder, same command, fresh process"
  plus the saved title. A closed tab restores its split layout the same way. Item
  carries `{layout subtree, per-pane folder+cmdline+title}`; layout code already
  serializes this for session restore. Scrollback is **not** restored; say so in the docs.
- **Confirm**: is a fresh process acceptable, or do you only want undo when the process
  was still running (delay the kill by ~10 s with a toast "undo")? The delayed kill is
  truer but means closed panes linger; I recommend it for a single pane only.

## 4. Focus history back/forward
- **Why**: Rex `navigate.back/forward` across tabs.
- **Design**: workspace keeps a ring of 32 pane IDs, pushing on focus change, skipping
  closed panes on pop. `ACT_NAV_BACK/FORWARD`. Replaces nothing (`ACT_FLIP_LAST` is
  settings, unrelated).
- **Confirm**: keys (Alt+Left/Right collide with shells; suggest Ctrl+Alt+Left/Right).

## 5. Event stream: drop marker and revision
- **Why**: Rex sends `event_dropped` for an oversized event instead of disconnecting.
- **Design**: when an event exceeds the slow-reader or message limit, send
  `MSG_EVENT_DROPPED{revision}` and keep the connection; the client re-lists
  (already the plan for a revision gap in rex-lessons item 2). Never close on size.
  Add to the wire fuzz corpus.
- **Confirm**: none needed; fold into step 1 of the Rex plan.

## 6. Hostile-input rules for any file transfer
- **Why**: Rex's tar rules (reject absolute or `..` names, writes through earlier links,
  duplicates, hard links; require the end marker; unpack into a hidden dir, rename on success).
- **Design**: no feature now. Record the rules in `design/` so a future drop-files or
  paste-image feature follows them. Berth's drop handler (`input.c`) types paths only,
  which is already safe.
- **Confirm**: none; documentation only.

## 7. Agent activity view
- **Why**: Berth already parses OSC 7501 per pane (`status.c`). Rex adds an aggregated
  list grouped by priority (blocked, error, done, working, idle) or by session, per-state
  sound/notification/badge toggles, and "include idle".
- **Design**: palette-style overlay (`ACT_ACTIVITY`) listing panes from existing
  `PaneMeta` status records, sorted by priority then recency; Enter focuses the pane.
  Tab-bar dot per state already exists or is a small addition. No new wire messages:
  the window already has every pane's meta.
- **Confirm**: overlay vs. permanent sidebar? Overlay costs no layout work; recommended.

## 8. Windows toast for OSC 9/777 and agent states
- **Why**: Berth only flashes the taskbar (`flash_window`). Rex shows an in-app banner
  first, native notification only when unfocused, click focuses the tab, one setting per
  state.
- **Design**: setting `notify = off|blocked|blocked_done|all`, reusing the existing
  `flash` logic point (`main.c` ~L685). Toast via a notification-area balloon first
  (`Shell_NotifyIconW`, no packaging); click handler focuses the pane. Message text
  comes from the program, so strip control chars and cap at 200 chars.
- **Confirm**: balloon (works unpackaged, looks dated) vs. WinRT toast (needs an AppUserModelID shortcut)?

## 9. Reorder tabs / move tab to another window
- **Why**: rename exists; reorder and move do not. Rex `tab.move.forward/backward`,
  `transfer_window`.
- **Design**: reorder only: `ACT_TAB_MOVE_LEFT/RIGHT` (swap in workspace tab array,
  persists via the existing layout text) plus tab drag. Move-to-another-window skipped:
  Berth's one-window-one-session model makes it a host protocol change for little gain.
- **Confirm**: reorder only, OK?

## 10. Zoom with floating layers
- **Not applicable**: Berth has no floating panes. Revisit only if floats are added;
  then keep zoom state separate per layer.

## 11. Pane polish settings
Each is an independent live setting, fit for the preference lab; none needs wire changes.
- Dim inactive panes: `inactive_opacity` (content), `inactive_bg_opacity` (surface). Shader
  uniform; cheapest first candidate.
- Active pane highlight color, opacity, fade animation (80 ms).
- Focus follows mouse (`mouse.c` hover sets focus; off by default).
- Auto-balance splits on open/close (`layout.c`: reset ratios to equal share by leaf
  count; dragged dividers stay, as in Rex).
- "Restore default" per setting already exists via `ACT_RESET_SETTINGS`; check per-row.
- **Confirm**: which of the four to try first? Suggest dim-inactive and focus-follows-mouse.

## 12. Quick terminal
- **Why**: Berth lists the drop-down terminal as a gap. Worth copying from Rex:
  hide when focus is lost; hide from screen capture; choose the display.
- **Design**: global hotkey via `RegisterHotKey`, one extra top-level window slid from
  the screen edge hosting its own session. Capture exclusion is one call:
  `SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)` (Windows 10 2004+).
  Setting `quick_hotkey` empty by default.
- **Confirm**: worth the second window (and its own session) for a prototype, or skip?

## Addendum: Davy's behaviour comparison (11 Dec)
Davy's own Rex-vs-Berth analysis (a Linux 1.2.0 snapshot) mostly confirms the above. What changes:
- **Undo close (3) moves up.** Rex has an undo manager for window and block close, so the
  feature is not just a macOS one. New order: 5, 2, 3, 1, 4 (done), 7, 8, 11, 9, 12.
- **Capture formats.** Rex's `block capture` has three: text, HTML (keeps styling) and VT
  (keeps control sequences). The control API's `capture` should reserve a format byte for
  all three now, and ship text first. Large output comes in parts (Rex `max_bytes`, 960 KiB cap).
- **Detached backlog.** Rex keeps a bounded backlog for a detached terminal and ends the
  stream with an error ("backlog overflowed while no client was attached") if it overflows.
  Berth's host instead keeps full terminal state, so it needs no backlog; the slow-reader
  rule for an attached but stuck client is the case to test (see item 5).
- **Reattach restores focus.** Rex tries to restore the destination focus after attach.
  Berth restores the tab's focused pane already; keep that covered by a test.
- **Correction to the comparison.** Rex does have scrollback search (the macOS app lists
  "Find in Scrollback" and a vim-style copy mode with `/` search), so the "not confirmed" row can go.
- **Out of scope, unchanged:** service install, SQLite store, Tailscale, SSH, Lua, harness
  adapters beyond a skill guide.

## Left out on purpose
`ports`/`ports_changed` (needs process-tree and socket-table walking on Windows;
revisit if agents ask), Tailscale, SSH/SFTP/cp, tunnel block, Lua actions and prompts,
onboarding block, iOS sync.

## Suggested order
5 (with control API step 1), 2 (with `capture`), then 3, 1, 4 (done, PR 6), 7, 8, 11, 9, 12.
