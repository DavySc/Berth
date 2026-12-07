r"""End to end checks of sessions: every step is a real berth window (hidden)
talking to a real session host, and the pipe between them.

    python -I tests\sessions.py [name ...]    names: see the t_ functions

Only sessions called t-* are started or ended."""
import os, pathlib, re, struct, subprocess, sys, tempfile, time

TESTS = pathlib.Path(__file__).resolve().parent
BUILD = TESTS.parent / (os.environ.get("BERTH_BUILD") or "build")
EXE = str(BUILD / "berth.exe")
HERE = pathlib.Path(tempfile.mkdtemp(prefix="berth-sessions-"))
esc = lambda p: str(p).replace("\\", "\\\\")
failures = []
started = set()


def check(name, ok, detail=""):
    print(("  ok   " if ok else "  FAIL ") + name + ("" if ok else f"  {detail}"), flush=True)
    if not ok:
        failures.append(name)


def conf(name, extra=""):
    (HERE / name).write_text("shell = cmd\ntheme = ghostty-ish\n" + extra, encoding="ascii")


def window(session, lines, config="e.conf", timeout=90):
    """Runs one scripted window; returns (log, seconds, exit code)."""
    started.add(session)
    script = HERE / f"s-{session}.txt"
    script.write_text("\n".join(lines) + "\nquit\n", encoding="utf-8")
    log_path = pathlib.Path(str(script) + ".log")
    log_path.unlink(missing_ok=True)
    t0 = time.perf_counter()
    r = subprocess.run([EXE, "--session", session, "--config", str(HERE / config), "--script", str(script)],
                       timeout=timeout, cwd=HERE)
    if r.returncode not in (0, 1) or not log_path.exists():
        sys.exit(f"the window for {session} did not run (exit {r.returncode})")
    if r.returncode:
        failures.append(f"{session}: a scripted step failed")
    return log_path.read_text(encoding="utf-8", errors="replace"), time.perf_counter() - t0, r.returncode


def processes():
    out = subprocess.run(["powershell", "-NoProfile", "-Command",
                          "Get-CimInstance Win32_Process | ForEach-Object { "
                          "\"$($_.ProcessId)|$($_.ParentProcessId)|$($_.Name)|$($_.CommandLine)\" }"],
                         capture_output=True, text=True).stdout
    return [l.split("|", 3) for l in out.splitlines() if l.count("|") >= 3]


def host_of(session):
    pattern = re.compile(rf"--host --session {re.escape(session)}(\s|\"|$)")
    return [p for p in processes() if p[2].lower().startswith("berth") and pattern.search(p[3])]


def kill(session):
    subprocess.run([EXE, "--kill", "--session", session], timeout=30)


def info(log, which=-1):
    lines = [l for l in log.splitlines() if l.startswith("info")]
    return dict(re.findall(r"(\w+)=([^ ]*)", lines[which])) if lines else {}


def t_fullscreen():
    print("full-screen program, title, cursor, across a reattach")
    (HERE / "alt.vt").write_bytes(b"\x1b]0;my editor\x07\x1b[?1049h\x1b[2J\x1b[H\x1b[1;32mALT-SCREEN-BODY\x1b[0m"
                                  b"\x1b[6 q\x1b[10;5Hat-ten-five")
    (HERE / "leave.vt").write_bytes(b"\x1b[?1049l")
    (HERE / "alt.cmd").write_text(f'@echo off\necho PRIMARY-LINE\ntype "{HERE / "alt.vt"}"\npause >nul\n'
                                  f'type "{HERE / "leave.vt"}"\necho BACK-AGAIN\n')
    log, _, _ = window("t-alt", ["wait 1000", f'type "{esc(HERE / "alt.cmd")}"\\r', "expect at-ten-five",
                                 "shot alt1.bmp"])
    log2, _, _ = window("t-alt", ["wait 800", "expect ALT-SCREEN-BODY", "expect at-ten-five", "shot alt2.bmp",
                                  "type x", "expect BACK-AGAIN", "expect PRIMARY-LINE"])
    check("alternate screen restored, then primary screen under it", "FAIL" not in log + log2, log + log2)
    check("same pixels before and after", (HERE / "alt1.bmp").read_bytes() == (HERE / "alt2.bmp").read_bytes())


def t_status():
    print("agent status that changes while no window exists")
    window("t-st", ["wait 1000", f'type "{esc(BUILD / "demo-agent.exe")}"\\r', "expect Reading the project", "info"])
    time.sleep(8)
    log, _, _ = window("t-st", ["wait 800", "info", "type y", "expect 3 files changed", "info"])
    check("blocked shows on reattach", info(log, 0).get("status") == "blocked", log)
    check("answering it works", info(log).get("status") == "done" and "FAIL" not in log, log)


def t_exits():
    print("programs that exit while no window exists")
    log, _, _ = window("t-ex", ["wait 1000",
                                "key Ctrl+Shift+T", "wait 600", "type ping -n 9 127.0.0.1 >nul & exit 0\\r",
                                "key Ctrl+Shift+T", "wait 600", "type ping -n 9 127.0.0.1 >nul & exit 3\\r", "info"])
    check("three tabs", info(log).get("tabs") == "3", log)
    time.sleep(10)
    log, _, _ = window("t-ex", ["wait 800", "info"])
    check("clean exit removed, failed one kept", info(log).get("tabs") == "2", log)
    window("t-last", ["wait 1000", "type ping -n 9 127.0.0.1 >nul & exit 0\\r"])
    time.sleep(11)
    check("host leaves when its last program ends", not host_of("t-last"))


def t_end():
    print("ending")
    window("t-end", ["wait 1000", "info"], config="end.conf")
    check("on_close = end-programs leaves no host", not host_of("t-end"))
    window("t-quit", ["wait 1000", "key Ctrl+Shift+D", "wait 600", "key Ctrl+Shift+P", "type quit and end",
                      "key Enter", "wait 3000"])
    check("the palette's quit and end leaves no host", not host_of("t-quit"))
    window("t-kp", ["wait 1000", "key Ctrl+Shift+D", "wait 600", "type ping -n 60 127.0.0.1\\r", "wait 600",
                    "key Ctrl+Shift+W", "wait 800", "info"])
    host = host_of("t-kp")
    check("host stays after the window", len(host) == 1, host)
    kids = [p for p in processes() if host and p[1] == host[0][0] and p[2].lower() == "cmd.exe"]
    check("closed pane's shell is gone, the other runs", len(kids) == 1, kids)
    check("its ping is gone too", not [p for p in processes() if "ping -n 60" in p[3]])
    kill("t-kp")
    check("--kill stops the host and the shell", not host_of("t-kp") and
          not [p for p in processes() if p[0] == (kids[0][0] if kids else "-")])


def t_scrollback():
    print("100k lines of scrollback")
    (HERE / "big.txt").write_text(
        "".join(f"line-{i:06d} the quick brown fox jumps over the lazy dog\n" for i in range(100000)))
    log, _, _ = window("t-sb", ["wait 1000", f'type type "{esc(HERE / "big.txt")}" & echo BIG-^DONE\\r',
                                "expect BIG-DONE", "wait 500", "info"], config="big.conf", timeout=300)
    before = info(log)
    log, took, _ = window("t-sb", ["wait 100", "info", "expect BIG-DONE"], config="big.conf")
    after = info(log)
    check("same scrollback length", before.get("scroll") == after.get("scroll"), f"{before} {after}")
    print(f"       scrollback {after.get('scroll')}, reattach window {took:.2f} s")


def flood(session, reattach, split=False):
    n = 30000
    (HERE / "flood.py").write_text(
        "import sys,time\n"
        f"for i in range({n}):\n"
        "    sys.stdout.write(f'\\x1b[3{i%7+1}mn{i:05d};\\x1b[0m\\n'); sys.stdout.flush()\n"
        "    if i % 20 == 0: time.sleep(0.002)\n"
        "print('FLOOD-END')\n")
    start = ["wait 1000", f'type python -I "{esc(HERE / "flood.py")}"\\r', "expect n00100;"]
    finish = ["expect FLOOD-END", "wait 500", f"dump {session}.txt"]
    if split:  # two busy panes: one keeps talking while the other is being sent
        start += ["key Ctrl+Shift+D", "wait 600", f'type python -I "{esc(HERE / "flood.py")}"\\r', "expect n00100;"]
    if reattach:
        window(session, start, config="big.conf")
        for _ in range(4):  # attach and leave again while it is printing
            window(session, ["wait 300"], config="big.conf")
        window(session, finish, config="big.conf", timeout=200)
    else:
        window(session, start + finish, config="big.conf", timeout=200)
    text = (HERE / f"{session}.txt").read_text(encoding="utf-8", errors="replace")
    got = [int(x) for x in re.findall(r"n(\d{5});", text)]
    print(f"       {len(got)} numbered lines, {n - len(set(got))} missing, {len(got) - len(set(got))} duplicated")
    return got == list(range(n))


def t_flood():
    print("output arriving while windows come and go")
    check("every line once, in order, with one window", flood("t-f1", False))
    check("every line once, in order, across 5 reattaches", flood("t-f2", True))
    check("same with two busy panes (newer one)", flood("t-f3", True, split=True))


def t_pipe():
    print("the pipe: size memory, who may open it, junk, a second host")
    log, _, _ = window("t-sz", ["wait 1000", "size 900 500", "wait 500", "info"])
    first = info(log).get("size")
    log, _, _ = window("t-sz", ["wait 800", "info"])
    check("window size comes back", first and info(log).get("size") == first, f"{first} {log}")

    sid = subprocess.run(["whoami", "/user", "/fo", "csv", "/nh"], capture_output=True,
                         text=True).stdout.split(",")[1].strip().strip('"')
    name = f"\\\\.\\pipe\\berth-{sid}-t-sz"
    acl = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         f"$c = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'berth-{sid}-t-sz', 'InOut'); $c.Connect(3000); "
         "$s = $c.GetAccessControl(); \"owner=$($s.GetOwner([System.Security.Principal.SecurityIdentifier]))\"; "
         "$s.GetAccessRules($true,$true,[System.Security.Principal.SecurityIdentifier]) | ForEach-Object { "
         "\"$($_.AccessControlType) $($_.IdentityReference) $($_.PipeAccessRights)\" }; $c.Dispose()"],
        capture_output=True, text=True).stdout.strip().splitlines()
    check("owned by me, and only I have access",
          len(acl) == 2 and acl[0] == f"owner={sid}" and acl[1].startswith(f"Allow {sid} "), acl)

    host = [h[0] for h in host_of("t-sz")]
    frame = lambda t, payload: t + struct.pack(">I", len(payload)) + payload
    hello = frame(b"H", struct.pack(">IB", 1, 0))
    junk = [
        b"\x00" * 64, b"GET / HTTP/1.1\r\n\r\n", frame(b"H", b"x"), b"H\xff\xff\xff\xff",
        hello + b"I\x7f\xff\xff\xff", hello + frame(b"N", b"\0" * 3),
        hello + frame(b"R", struct.pack(">IHHHH", 1, 0, 0, 0, 0)), hello + frame(b"?", b"what"),
        hello + frame(b"I", struct.pack(">I", 999)) + frame(b"K", struct.pack(">I", 999)),
    ]
    sent = 0
    for j in junk:
        for _ in range(50):
            try:
                with open(name, "r+b", buffering=0) as f:
                    f.write(j)
                    time.sleep(0.2)
                sent += 1
                break
            except OSError:
                time.sleep(0.1)
    check("every junk connection was accepted and then dropped", sent == len(junk), sent)
    check("the host survived it", [h[0] for h in host_of("t-sz")] == host)
    log, _, _ = window("t-sz", ["wait 800", "type echo AFTER-^JUNK\\r", "expect AFTER-JUNK", "info"])
    check("and still serves its session", "FAIL" not in log and info(log).get("tabs") == "1", log)

    second = subprocess.run([EXE, "--host", "--session", "t-sz"], timeout=10)
    check("a second host for the same session refuses",
          second.returncode == 1 and [h[0] for h in host_of("t-sz")] == host, second.returncode)
    bad = subprocess.run([EXE, "--host", "--session", "..\\x"], timeout=10)
    check("a session name cannot leave the pipe namespace", bad.returncode == 2, bad.returncode)


def t_host_dies():
    print("the host dies under a window")
    started.add("t-die")
    (HERE / "die.txt").write_text("wait 5000\nshot lost.bmp\nquit\n")
    w = subprocess.Popen([EXE, "--session", "t-die", "--config", str(HERE / "e.conf"), "--script",
                          str(HERE / "die.txt")], cwd=HERE)
    time.sleep(2.5)
    for h in host_of("t-die"):
        subprocess.run(["taskkill", "/F", "/PID", h[0]], capture_output=True)
    check("window survives and closes normally", w.wait(30) == 0 and (HERE / "lost.bmp").exists())


def t_resize():
    print("resizing while a program prints leaves window and host equal")
    # text placed from the right edge lands elsewhere if the two sides resize at different points
    B = chr(92)
    (HERE / "flood.py").write_text(
        "import sys, time" + chr(10) +
        "for i in range(20000):" + chr(10) +
        f"    sys.stdout.write(f'n{{i:05d}}{B}x1b[999G{B}x1b[6D<edge>{B}n')" + chr(10) +
        "    if i % 10 == 0: sys.stdout.flush(); time.sleep(0.001)" + chr(10) +
        "print('FLOOD-' + 'END')" + chr(10))
    resizes = []
    for k in range(40):
        resizes += [f"size {700 + 37 * (k % 9)} 600", "wait 20"]
    live, _, _ = window("t-div", ["size 1000 600", "wait 800", f'type python -I "{esc(HERE / "flood.py")}"{B}r',
                                  "expect n00100", *resizes, "size 1000 600", "expect FLOOD-END", "wait 1500",
                                  "dump live.txt"], config="big.conf", timeout=200)
    again, _, _ = window("t-div", ["wait 1000", "dump again.txt"], config="big.conf")
    read = lambda n: (HERE / n).read_text(encoding="utf-8", errors="replace").splitlines()
    a, b = read("live.txt"), read("again.txt")
    differ = sum(x != y for x, y in zip(a, b)) + abs(len(a) - len(b))
    check("every line is the same in both", differ == 0 and len(a) > 20000 and "FAIL" not in live + again,
          f"{differ} of {len(a)}/{len(b)} lines differ")


def main():
    conf("e.conf")
    conf("big.conf", "scrollback = 100000\n")
    conf("end.conf", "on_close = end-programs\n")
    tests = {n[2:]: f for n, f in list(globals().items()) if n.startswith("t_")}
    try:
        for name in sys.argv[1:] or tests:
            tests[name]()
    finally:
        for session in started:
            kill(session)
    print(f"{len(failures)} failure(s); files in {HERE}")
    sys.exit(1 if failures else 0)


main()
