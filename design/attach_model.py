"""A model of one pane shared by the session host and a window, searched
exhaustively. Run:  python -I design/attach_model.py

What the design must guarantee, however it is built:
  SAME     what a window shows is a state the host's terminal has been in
  CAUGHTUP when nothing is in flight, window and host agree
  HOME     opening a window after the last one is gone gets the session

A terminal is modelled as the sequence of things done to it ("o" output, "r"
resize): two terminals are equal when the same things happened in the same order.
Each action below is atomic, as the locks in host.c make it. Bounds: 2 chunks of
output, 1 resize, 2 windows one after the other."""
from collections import deque, namedtuple

OUTPUTS, RESIZES, WINDOWS = 2, 1, 2

# conns[i] is the i-th window: alive (the process runs), up/down (messages in
# flight to the host and to the window), log (its terminal, None before the
# snapshot), refused (it was told the session is taken).
Conn = namedtuple("Conn", "alive up down log refused")
# view: which connection the host streams to, or None
State = namedtuple("State", "host outputs resizes view conns")


def step(s, design):
    """Yields (what happened, next state)."""
    def conn(i, c, **changes):
        return s._replace(conns=s.conns[:i] + (c,) + s.conns[i + 1:], **changes)

    def to_view(msg):
        if s.view is None:
            return s.conns
        c = s.conns[s.view]
        if not c.alive:  # writing to a closed pipe goes nowhere
            return s.conns
        return s.conns[:s.view] + (c._replace(down=c.down + (msg,)),) + s.conns[s.view + 1:]

    if s.outputs < OUTPUTS:
        item = f"o{s.outputs + 1}"
        yield (f"program prints {item}",
               s._replace(host=s.host + (item,), outputs=s.outputs + 1, conns=to_view(item)))

    n = len(s.conns)
    if n < WINDOWS and all(not c.alive for c in s.conns):
        yield (f"window {n + 1} opens", s._replace(conns=s.conns + (Conn(True, ("hello",), (), None, False),)))

    for i, c in enumerate(s.conns):
        w = f"window {i + 1}"
        if c.alive and c.log is not None:
            if s.resizes < RESIZES:
                item = f"r{s.resizes + 1}"
                if design == "today":  # its own copy changes at once
                    new = c._replace(log=c.log + (item,), up=c.up + (item,))
                else:                  # only ask; resize when the host says so
                    new = c._replace(up=c.up + (item,))
                yield f"{w} resizes ({item})", conn(i, new, resizes=s.resizes + 1)
        if c.alive and c.down:
            msg, rest = c.down[0], c.down[1:]
            if msg == "taken":
                new = c._replace(down=rest, refused=True)
            elif isinstance(msg, tuple):  # the snapshot
                new = c._replace(down=rest, log=msg)
            else:
                new = c._replace(down=rest, log=c.log + (msg,))
            yield f"{w} reads {msg}", conn(i, new)
        if c.alive and not c.refused:
            yield f"{w} closes", conn(i, c._replace(alive=False, down=(), up=c.up + ("eof",)))

        # the host reads this connection (each has its own thread, so a newer
        # connection can be served before an older one has been read to the end)
        if not c.up:
            continue
        msg, rest = c.up[0], c.up[1:]
        c2 = c._replace(up=rest)
        if msg == "hello":
            if s.view is None:
                yield f"host attaches {w}", conn(i, c2._replace(down=c2.down + (s.host,)), view=i)
            elif design == "today" or s.conns[s.view].alive:
                yield f"host refuses {w}", conn(i, c2._replace(down=c2.down + ("taken",)))
            # else: the old window is dead; wait until its connection is drained
        elif msg == "eof":
            yield f"host detaches {w}", conn(i, c2, view=None if s.view == i else s.view)
        else:  # a resize
            conns = s.conns[:i] + (c2,) + s.conns[i + 1:]
            if design != "today" and s.view is not None and conns[s.view].alive:
                v = conns[s.view]
                conns = conns[:s.view] + (v._replace(down=v.down + (msg,)),) + conns[s.view + 1:]
            yield f"host applies {msg}", s._replace(host=s.host + (msg,), conns=conns)


def broken(s):
    for i, c in enumerate(s.conns):
        if c.refused and all(not o.alive for o in s.conns[:i]):
            return "HOME"
        if not c.alive or c.log is None:
            continue
        if not c.down and not c.up and c.log != s.host:
            return "CAUGHTUP"  # first: this one does not heal
        if c.log != s.host[:len(c.log)]:
            return "SAME"
    return None


def search(design):
    start = State((), 0, 0, None, ())
    came_from = {start: None}
    todo = deque([start])
    found = {}
    while todo:
        s = todo.popleft()
        for action, t in step(s, design):
            if t in came_from:
                continue
            came_from[t] = (s, action)
            bad = broken(t)
            if bad:  # breadth first, so the first trace is a shortest one
                if bad not in found:
                    trace, at = [], t
                    while came_from[at]:
                        at, did = came_from[at]
                        trace.append(did)
                    found[bad] = (trace[::-1], t)
            todo.append(t)  # go on: a worse failure may lie behind this one
    return len(came_from), found


for design in ("today", "proposed"):
    states, found = search(design)
    print(f"{design}: {states} states, " + (f"broken: {', '.join(sorted(found))}" if found else "all three hold"))
    for name, (trace, state) in sorted(found.items()):
        print(f"  {name}, shortest way there:")
        for did in trace:
            print(f"    {did}")
        window = next((c.log for c in state.conns if c.alive and c.log is not None), None)
        if window is not None:
            print(f"    -> host {state.host}, window {window}")
