"""The shape of src, checked: which modules are pure, and that nothing pure
reaches into Windows. Also that every header says who may call it.

A pure module is C and libghostty-vt only, so it builds into a unit test or the
simulator and behaves the same every time. A thin one talks to Windows. Arrows
point one way: thin may include pure, never the reverse."""
import pathlib, re, sys

SRC = pathlib.Path(__file__).resolve().parent.parent / "src"

PURE = {"actions", "agents", "board", "importer", "boardcols", "check", "conformance", "copymode", "ctl", "envblock", "focushist", "frame", "keymap", "keys", "lb", "lb_live", "layout", "limits", "mirror", "pointer",
        "search", "session", "settings", "spans", "status", "term", "text", "theme", "undoclose", "urls", "wire", "workspace"}
THIN = {"app", "boardwin", "client", "ctl_main", "demo_agent", "events", "glyph", "gpu", "host", "input", "lb_main", "link", "main", "modes",
        "mouse", "palette", "pane", "pty", "queue", "render", "script", "win"}
# what a pure module may take from outside src
OUTSIDE = {"assert.h", "intrin.h", "stdbool.h", "stddef.h", "stdint.h", "stdio.h", "stdlib.h",
           "string.h", "wchar.h", "ghostty/vt.h",
           "ctype.h", "stdarg.h", "time.h", "../vendor/sqlite/sqlite3.h"} # SQLite is the one library the task log needs

# The task log core is a library of its own (taskboard/): it may include only itself, libc and SQLite,
# so another program can take it without taking the terminal.
CORE = {"lb", "lb_live", "agents", "importer", "board"}
CORE_OUTSIDE = {"ctype.h", "stdarg.h", "stdbool.h", "stddef.h", "stdint.h", "stdio.h", "stdlib.h", "string.h", "time.h",
                "../vendor/sqlite/sqlite3.h"}

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]+([<"])([^>"]+)[>"]', re.MULTILINE)


def problems():
    for path in sorted(SRC.glob("*.[ch]")):
        name, text = path.stem, path.read_text(encoding="utf-8")
        if (name in PURE) == (name in THIN):
            yield f"{path.name}: list it in tests/layering.py as pure or thin, exactly one"
            continue
        if path.suffix == ".h":
            head = text[:text.find("*/")]
            for word in ("Thread:", "Locks:", "Owns:"):
                if word not in head:
                    yield f"{path.name}: its first comment does not say {word}"
        if name not in PURE:
            continue
        if name in CORE:
            for kind, what in INCLUDE.findall(text):
                if what not in CORE_OUTSIDE and not (kind == '"' and what.removesuffix(".h") in CORE):
                    yield f"{path.name} is task log core and includes {what}: the core takes only core files, libc and SQLite"
        for kind, what in INCLUDE.findall(text):
            if what in OUTSIDE:
                continue
            if kind == "<" and what not in OUTSIDE:
                yield f"{path.name} is pure and includes <{what}>"
            if kind == '"' and what.removesuffix(".h") not in PURE:
                yield f'{path.name} is pure and includes "{what}"'
    present = {p.stem for p in SRC.glob("*.[ch]")}
    for gone in sorted((PURE | THIN) - present):
        yield f"tests/layering.py lists {gone}, which is not in src"


def main():
    found = list(problems())
    for line in found:
        print("  FAIL " + line)
    if not found:
        print(f"  ok   {len(PURE)} pure modules include nothing of the {len(THIN)} others")
    sys.exit(1 if found else 0)


if __name__ == "__main__":
    main()
