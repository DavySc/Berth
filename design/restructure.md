# Restructuring berth: a proposal

All six steps of the order of work are built (branch `restructure`). The text below is the proposal as it was written, before any of it. Where
the code differs: the host asks the link whether a window's process still runs
rather than being handed a process handle; resizes are sent one at a time per
pane (`mirror.h`), which the proposal missed; and the resize experiment is now
`tests/sessions.py resize`. Of the limits, only those two modules must agree on
moved to `limits.h`; message sizes stayed in `wire.h`, which owns them.

## What is wrong with the shape today

The code works and is tested from outside. It is hard to learn from and hard to
test from inside, for four reasons:

1. **Decisions are mixed with Windows.** What the session host does when a window
   attaches or a program exits is interleaved with pipes, threads and three locks
   (`host.c`, 601 lines). The only way to test an ordering is to hope it happens.
2. **Drawing changes things.** `copy_spans`, called while a frame is built, moves
   the view and rewrites the selection. `render.c` reads the global `app` about 77
   times.
3. **One header for the window.** `berth.h` (255 lines) declares nearly
   everything, so any module may call any other, and which thread may call what is
   in comments here and there.
4. **The same thing twice.** Two byte queues (pipe, pty), two sets of terminal
   callbacks (host, window).

## Two bugs that come from the shape

I modelled one pane, the host and a window, and searched every ordering
(`attach_model.py`; `python -I design/attach_model.py` takes a second). It states
three things that must hold however the code is written:

| Name | Meaning |
| --- | --- |
| SAME | what a window shows is a state the host's terminal has been in |
| CAUGHTUP | with nothing in flight, window and host agree |
| HOME | opening a window after the last one is gone gets your session |

Today's protocol breaks all three. The design below holds all three in the model
(1346 states).

**Resizing during output leaves the window different from the host. This is real:**
it happened in 3 of 3 runs here. The window resizes its copy at once; output
already on its way was meant for the old width, and the host handles it at the old
width.

```
host prints a line ─────────────┐ (in flight)
window resizes its copy, tells host
window reads the line  ◄────────┘ applied at the NEW width
host reads "resize"               its copy has the line at the OLD width
```

A program that places text from the right edge (progress bars, clocks) then ends
up in different columns, and what you see changes when you reopen the window.
Plain wrapped text re-flows and heals, which is why no test noticed.

**A new window can be refused the session of a closed one.** If the host has not
finished with the old connection when the new window knocks, it answers "taken",
and berth moves on to another session: your programs seem gone (they are not).
Found by the model, **not reproduced**; it needs the host to be busy at that
moment.

## The shape proposed

```
            pure: no Windows, no threads, no clock
  ┌───────────────────────────────────────────────────────┐
  │ layout  status  text  settings  wire  workspace       │  exists
  │ session   what the host does, as one state machine    │  new
  │ search  copymode  selection  keymap   (on a terminal) │  carved out
  │ frame     snapshot in, rectangles out                 │  carved out
  └───────────────────────────────────────────────────────┘
            thin: Windows, threads, nothing to decide
  ┌───────────────────────────────────────────────────────┐
  │ queue  pty  link  gpu  glyph  host_main  window_main  │
  └───────────────────────────────────────────────────────┘
```

An arrow only ever points up: a pure module cannot include a thin one. A small
script in `build.bat check` enforces it.

### 1. The host: one state machine, one thread

```c
/* session.h - what the session host does. No threads, locks, clock or Windows:
 * the same events in the same order always give the same effects. */
typedef struct {
  void (*send)(void *io, Conn c, const WireMsg *m, const void *data, size_t len);
  bool (*spawn)(void *io, int pane, const Spawn *what);
  void (*write)(void *io, int pane, const void *data, size_t len);
  void (*resize)(void *io, int pane, int cols, int rows);
  void (*end)(void *io, int pane);
} SessionIo;

void session_message(Session *s, Conn from, const WireMsg *m);
void session_closed(Session *s, Conn which);
void session_output(Session *s, int pane, const uint8_t *data, size_t len);
void session_exited(Session *s, int pane, uint32_t code);
```

The threads around it only move bytes: pty readers and the pipe reader put events
in bounded queues, one thread takes them out and calls these. The three locks and
their ordering rules disappear. A full queue makes its reader wait, which is the
backpressure that `throttle()` does by polling today.

The price is that one thread parses every pane. The window already does that (one
reader thread feeds all panes), so the ceiling end to end does not move. By
arithmetic from the measured 122 MiB/s for color-heavy text, a 64 KiB read holds
the thread for about 0.5 ms; that is the most a flood in one pane should add to an
echo in another. Measured since (MEASUREMENTS.md): the same latency as before.

**What this buys: a simulator.** A test plays the pipe and the programs, picks
events at random from a seed (attach, close, print, resize, exit, kill, failed
spawn, broken pipe, slow window), and checks SAME, CAUGHTUP and HOME after every
step with real terminals on both sides. Millions of orderings per run; a failure
is a seed you can replay.

### 2. Protocol version 2

| Change | Why |
| --- | --- |
| The window asks to resize; the host answers `RESIZED` in line with the output, and only then does the window reflow its copy | fixes the first bug |
| A hello from a new window waits while the old, dead window's connection is read to its end | fixes the second |
| The start folder is a field of `NEW`, not an extra line in the settings | removes the side channel |
| Pane state is written field by field, not as raw memory | no layout assumptions between builds |

Costs: after a resize the text re-flows one round trip later (not measured; the
echo round trip is under 1 ms). And **a new window cannot attach to a host from the
old version**: finish or `--kill` your running sessions first.

### 3. Drawing: collect, then draw

```
collect   UI thread; locks each pane once; copies cells, highlights, title,
          status into a FrameInput. The only step that reads a terminal.
build     FrameInput -> list of rectangles. No locks, no globals, no state
          changed. Testable without a window: "dividers meet" is a unit test.
present   gpu.c, as today.
```

Whatever drawing changes today (keeping the copy cursor in view) moves to an
update step that runs before `collect`. This is also where redrawing only changed
rows would go later.

### 4. Search, copy mode, mouse, keys

Each gets its state as a struct, takes a terminal and an input, and returns what
should happen (`copy this`, `scroll there`, `open that`) without doing it. The
window does it. Their current scripts become unit tests that run in milliseconds,
and the scripts stay as a few end-to-end checks.

### 5. Headers and limits

`berth.h` splits into one header per module. Each starts with the same three
lines, so you can read a module's contract without reading the module:

```c
/* find.h - scrollback search.
 * Thread: UI only.  Locks: caller holds the pane lock for find_spans.
 * Owns: the search state; borrows the pane's terminal. */
```

Limits shared between modules (panes, title length, message sizes) move to
`limits.h`. Host and window share one `PaneMeta` and one set of callbacks.

## Order of work

Each step builds, passes `build.bat check` and is committed on its own.

1. `queue`: one bounded byte queue instead of two.
2. `session` + simulator, **with today's protocol**. The simulator should find
   both bugs by itself; if it does not, the simulator is not good enough.
3. Protocol 2. The simulator goes green. The resize experiment becomes a test.
4. Headers and the layering check.
5. `frame`.
6. Search, copy mode, mouse, keys.

Steps 1 to 3 are the valuable ones. 4 to 6 are about reading and testing the
window, and can wait or be dropped.

## What the model does not say

It has one pane, one resize, two output chunks and two windows. It has no exits,
no pane creation or closing, no full queues and no failures. Its "proposed" result
assumes the host can tell that a window is dead (by watching the client process);
I have not tried that. The simulator in step 2 is what would cover the rest.

## Questions worth answering before building

Try predicting each before changing the model and running it.

1. The model attaches in one atomic step. Real attach sends panes one at a time
   while the others keep printing. Which property is at risk, and which line of
   `host.c` protects it today?
2. In the proposal, the program learns the new size from the host, possibly after
   printing more at the old one. Window and host agree. Is the picture *right*?
   Can any terminal make it right?
3. If the host answered "newest window wins" instead of waiting, HOME would hold
   trivially. What would you lose?
