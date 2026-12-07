r"""Runs tests\ui\*.txt, each in its own hidden window and private session.

    python -I tests\run_ui.py [name ...]      BERTH_BUILD=build-asan to pick a build

A script passes when berth exits with 0 (no FAIL in its log). {TMP} and {HOME}
in a script stand for a scratch folder and the user's profile. A first line
"# args: ..." is added to berth's command line."""
import os, pathlib, subprocess, sys, tempfile

TESTS = pathlib.Path(__file__).resolve().parent
EXE = TESTS.parent / (os.environ.get("BERTH_BUILD") or "build") / "berth.exe"


def run(script, tmp):
    text = script.read_text(encoding="utf-8")
    text = text.replace("{TMP}", str(tmp)).replace("{HOME}", os.environ["USERPROFILE"])
    copy = tmp / script.name
    copy.write_text(text, encoding="utf-8")
    log = pathlib.Path(str(copy) + ".log")
    first = text.split("\n", 1)[0]
    extra = first[len("# args: "):] if first.startswith("# args: ") else ""
    try:
        line = subprocess.list2cmdline([str(EXE), "--config", str(TESTS / "ui" / "test.conf"), "--script", str(copy)])
        code = subprocess.run(line + " " + extra, timeout=180).returncode
    except subprocess.TimeoutExpired:
        code = "timeout"
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines() if log.exists() else []
    bad = [l for l in lines if l.startswith("FAIL")]
    ok = code == 0 and not bad
    print(("  ok   " if ok else "  FAIL ") + script.stem + ("" if ok else f"  (exit {code})"))
    for line in bad:
        print("         " + line)
    return ok


def main():
    scripts = sorted((TESTS / "ui").glob("*.txt"))
    if sys.argv[1:]:
        scripts = [s for s in scripts if s.stem in sys.argv[1:]]
    if not EXE.exists() or not scripts:
        sys.exit(f"nothing to run ({EXE})")
    sys.stdout.reconfigure(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="berth-ui-", ignore_cleanup_errors=True) as tmp:
        failed = [s.stem for s in scripts if not run(s, pathlib.Path(tmp))]
    print(f"{len(scripts)} UI scripts, {len(failed)} failed")
    sys.exit(1 if failed else 0)


main()
