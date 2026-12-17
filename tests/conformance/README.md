# The conformance tables

A portable statement of what a terminal does with a byte stream. Each `.txt`
file is a list of cases: bytes in, what must be true after. Any terminal
implementation can be checked against them — that is the point. berth runs
them in its own checks (`build.bat test`; the runner is `src/conformance.c`),
but nothing in the format belongs to berth.

The format is specified in a comment at the top of every file, and in
`src/conformance.h`. In short: a case is `case NAME` at the left edge, then
indented steps — `feed` (bytes, the rest of the line, escaped as in C),
`size`, `split`, `known-divergence`, and `expect` checks on the cursor, rows,
replies, cell styles, links, titles, modes, scrollback, progress and prompt
marks. Positions are zero-based. Unknown words are errors, so a misspelled
check cannot pass silently.

`split` on a case means: run its one feed cut at every byte boundary as well.
A parser must survive any cut of any stream.

The cases say what a correct terminal does, with xterm, DEC's manuals and
ECMA-48 as the reference. Where this build (libghostty-vt 1.0.3) differs, the
case carries `known-divergence` and the reason: reported on every run, never
failed, and the runner says when one is gone so its mark can be removed.
Currently three:

- a wrap stays pending even with DECAWM off (xterm sets none) — `modes.txt`
- the Windows shorthand of OSC 9;4 (`ESC ] 9;4;50`) is not read; progress
  wants its state given: `ESC ] 9;4;1;50` — `osc.txt`
- and the bare shorthand does not remove progress either; removal wants
  `ESC ] 9;4;0` — `osc.txt`

The answers that name the terminal (DA1, DA2, DA3, XTVERSION) are berth's
declared identity; another implementation answers its own and edits those
cases.

Not covered here: keyboard encoding (key presses, not bytes), mouse input,
rendering and fonts, the Kitty graphics protocol, and snapshot fidelity. The
table grammar is deliberately small; if you need a new check, add a word to
the grammar and a row to `src/conformance.c`'s runner in the same change.
