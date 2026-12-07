r"""Reproduces: resizing during output leaves the window's copy of a terminal
different from the host's (see restructure.md). Build first, then

    python -I design\resize_divergence.py

A hidden window resizes while a program prints text placed from the right edge;
its text is then compared with what a second window is given by the host. Starts
and ends only its own sessions, t-div0 to t-div2. Fails (exit 1) while the bug
is there."""
import pathlib, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = str(ROOT / "build" / "berth.exe")
HERE = pathlib.Path(tempfile.mkdtemp(prefix="berth-div-"))
RUNS = 3
(HERE / "c.conf").write_text("shell = cmd\nscrollback = 100000\n")
(HERE / "flood.py").write_text(r"""import sys, time
for i in range(20000):
    sys.stdout.write(f'n{i:05d}\x1b[999G\x1b[6D<edge>\n')
    if i % 10 == 0: sys.stdout.flush(); time.sleep(0.001)
print('FLOOD-' + 'END')
""")


def window(session, name, lines):
    script = HERE / f"{name}.script"
    script.write_text("\n".join(lines) + f"\ndump {name}.txt\nquit\n")
    subprocess.run([EXE, "--session", session, "--config", str(HERE / "c.conf"), "--script", str(script)],
                   timeout=200, cwd=HERE, check=True)
    return (HERE / f"{name}.txt").read_text(encoding="utf-8", errors="replace").splitlines()


different = 0
for run in range(RUNS):
    session = f"t-div{run}"
    resizes = []
    for k in range(40):
        resizes += [f"size {700 + 37 * (k % 9)} 600", "wait 20"]
    flood = str(HERE / "flood.py").replace("\\", "\\\\")
    try:
        live = window(session, f"live{run}", ["size 1000 600", "wait 800", f'type python -I "{flood}"\\r',
                                               "expect n00100", *resizes, "size 1000 600", "expect FLOOD-END",
                                               "wait 1500"])
        again = window(session, f"again{run}", ["wait 1000"])
    finally:
        subprocess.run([EXE, "--kill", "--session", session], timeout=30)
    lines = sum(a != b for a, b in zip(live, again)) + abs(len(live) - len(again))
    different += lines > 0
    print(f"run {run}: {len(live)} lines in the window, {len(again)} from the host, {lines} differ")
print(f"{different} of {RUNS} runs differ")
sys.exit(1 if different else 0)
