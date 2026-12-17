r"""Everything there is to check, in one run. Use `build.bat check`, which sets up
the compiler this needs.

    build.bat check              all stages
    build.bat check unit ui      only these

Stages: vendor (the checked-in binaries against vendor/SHA256SUMS), layers
(pure modules include nothing of Windows; layering.py), unit
(unit tests and the session simulator, release and ASan), analyze (MSVC /analyze), fuzz (every target,
from the corpus in tests\corpus, a fixed number of inputs and a fixed seed), ui
(tests\ui\*.txt, release and ASan), lines (pixel check), sessions (reattaching,
the pipe; release). Windows are hidden and use private sessions; sessions of your
own are not touched."""
import hashlib, os, pathlib, subprocess, sys, tempfile, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
TESTS = ROOT / "tests"
FUZZ_RUNS = {"config": 100_000, "text": 1_000_000, "wire": 200_000, "conformance": 100_000, "resume": 200_000}


def run(command, **env):
    return subprocess.run(command, cwd=ROOT, env={**os.environ, **env}).returncode == 0


def build(target):
    return run(["cmd", "/c", str(ROOT / "build.bat"), target])


def python(script, *args, **env):
    return run([sys.executable, "-I", str(TESTS / script), *args], **env)


def vendor():
    ok = True
    for line in (ROOT / "vendor" / "SHA256SUMS").read_text().splitlines():
        want, name = line.split(" *")
        got = hashlib.sha256((ROOT / "vendor" / name).read_bytes()).hexdigest()
        print(("  ok   " if got == want else "  FAIL ") + name)
        ok = ok and got == want
    return ok


def layers():
    return python("layering.py")


def unit():
    return build("test") and build("asan")


def analyze():
    return build("analyze")


def fuzz():
    if not build("fuzz"):
        return False
    ok = True
    for name, runs in FUZZ_RUNS.items():
        # new inputs go to a scratch corpus; the checked-in one is only read
        with tempfile.TemporaryDirectory() as scratch:
            r = subprocess.run([str(ROOT / "build-fuzz" / f"fuzz_{name}.exe"), f"-runs={runs}", "-seed=1",
                                "-max_len=600", f"-artifact_prefix={ROOT / 'build-fuzz'}{os.sep}",
                                scratch, str(TESTS / "corpus" / name)], capture_output=True, text=True,
                               errors="replace")
        print(("  ok   " if r.returncode == 0 else "  FAIL ") + f"fuzz_{name}, {runs} inputs")
        if r.returncode:
            print("\n".join(r.stderr.splitlines()[-40:]))
            ok = False
    return ok


def ui():
    if not (build("test") and build("asan")):
        return False
    ok = python("run_ui.py")
    # sanitizer reports from the window and the session host land in files
    with tempfile.TemporaryDirectory(prefix="berth-asan-", ignore_cleanup_errors=True) as logs:
        # quoted: the options are split at colons, and a Windows path has one
        ok = python("run_ui.py", BERTH_BUILD="build-asan", ASAN_OPTIONS=f"log_path='{logs}{os.sep}asan'") and ok
        for report in pathlib.Path(logs).iterdir():
            print(report.read_text(errors="replace")[:4000])
            ok = False
    return ok


def lines():
    return build("test") and python("check_lines.py")


def sessions():
    return build("test") and python("sessions.py")


STAGES = {f.__name__: f for f in (vendor, layers, unit, analyze, fuzz, ui, lines, sessions)}


def main():
    wanted = [a for a in sys.argv[1:] if a] or list(STAGES)
    unknown = [w for w in wanted if w not in STAGES]
    if unknown:
        sys.exit(f"unknown stage {unknown[0]}; stages: {' '.join(STAGES)}")
    failed = []
    for name in wanted:
        print(f"==== {name}", flush=True)
        start = time.monotonic()
        if not STAGES[name]():
            failed.append(name)
        print(f"==== {name}: {'FAILED' if name in failed else 'passed'} in {time.monotonic() - start:.0f} s",
              flush=True)
    print("all passed" if not failed else "FAILED: " + " ".join(failed))
    sys.exit(1 if failed else 0)


main()
