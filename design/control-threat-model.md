# Control: who can do what, and what is left over

`berthctl` and the control messages let one program read and drive the panes of a Berth
session. This note says what that opens, to whom, and what stops the rest. It goes with
`design/rex-lessons.md` (why) and the README section "Driving Berth from a program" (how).

## What is protected

- What is on the screen and in the scrollback of every pane, which can hold secrets a person typed or a program printed.
- The ability to type into a shell, which is the ability to run code as the person.
- The host's availability: a control must not make programs or the window slower or stuck.

## Who is on the other end of the pipe

| Who | Can connect? | What it gets |
| --- | --- | --- |
| A process of the same user, same integrity level | Yes: that is the feature | Everything above. It could already run code as the user, read their files and attach a debugger to the shell, so control adds convenience, not capability. |
| A process of another user | No | The pipe's access list names the account only; remote clients are refused; the client checks that the pipe's owner is itself before it says anything (`link.c`). |
| A lower-integrity process (a sandboxed program) | **Not verified** | The plan is to test it with a low-integrity process and a second account. Until that is done, do not claim it. |
| A program inside a pane | Yes, as any process of the user | It finds the session through `BERTH_SESSION`, which is set so that a program can find its own pane. It can therefore read and type into the other panes of the same session. It could do so without the variable (unnamed sessions are numbered 1 to 8, named ones can be listed under `\\.\pipe\`). The variable is a help, not a door. |
| A web page or anything over the network | No | There is no network listener: the pipe is local. |

The residual risk is: **anything that runs as you can read and type into your panes.** That is
the same as before. The setting stops `berthctl` and accidental use. It does **not** stop a
hostile process of yours that speaks the window protocol (`HELLO_ATTACH`): with no window attached it
becomes the view and can send input, and even turn `control` back on. Closing that needs an owner
check on window attach, which is outside this plan.

## What turns it off

- Setting `control = off` (Settings, group Agents; or the line in the settings file). The host
  ends every control connection at once and refuses new ones. The default is `on`.
- Only a window that has sent its settings can change this; a host left running by an older build ignores the setting until restarted, and a surviving host keeps its last value until a window attaches.
- A session does not accept control until the window has sent its settings, so a host that was started
  by a window with `control = off` never accepts one in the moments before the settings arrive.
- Elevated Berth uses pipe names of its own (NOTES.md), so an unelevated process cannot reach it.

## What limits a control that misbehaves

| Limit | Value | What happens past it |
| --- | --- | --- |
| Controls at once | 4 (`CTL_CONNS`) | The next is told "full" and hung up |
| Waits per control | 16 | "limit" |
| One request | 2 MiB | the frame is refused by the reader |
| One capture | 64 MiB of text, 32768 rows read | "too big" |
| Captures at once per control | 1 | "busy" |
| A chunk | 256 KiB, the next after the last has left | |
| Bytes waiting to be written to one control | 1 MiB for 10 s without catching up, or 8 MiB at once | dropped (the connection is closed) |
| A capture whose chunk has not left in 10 s | | dropped |

Memory: each control can hold one capture buffer of up to 64 MiB for up to 10 s, so four hold at most 256 MiB.

A control never slows a program: unlike the window, which is waited for on purpose, a slow
control is cut off. A control that never reads never holds more than the numbers above.

What a control can do to the window: type into a pane at the same time as the person (each message
goes in whole, never mixed byte by byte inside one), end a program, and make the host busy for the time a
capture of up to 32768 rows takes (measured at about 150 ms for 30000 rows of 80 columns under Wine; real
Windows is not measured). It cannot change what the window is sent.

## What is checked

- Every message parses or is refused; what parses writes back the same bytes (fuzzed).
- The session's control code is pure and driven through random histories (`tests/test_control.c`).
- Pane text printed by `berthctl ls` has control characters replaced and `--json` escapes them, so a title cannot send escape sequences to the reader's terminal.

## What is not checked

- Low-integrity and other-account processes against the real pipe (see above).
- Behaviour when a control and the window both type fast into one pane.
- OSC 7577 signed resume has its own token and is unaffected, but its threat model is still to be written next to this one.
