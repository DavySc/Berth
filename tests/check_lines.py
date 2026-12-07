"""Checks, in the pixels, that every line goes where it should.

    python -I tests\\check_lines.py [build\\berth.exe]

Runs berth hidden with a private session and reads screenshots back:
  1. split dividers end on the window edge, on another line or on the card
  2. every box-drawing character reaches the cell edges it should, so neighbours
     join up, at several line heights and letter spacings
"""
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unicodedata

sys.stdout.reconfigure(encoding="utf-8")
ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build" / "berth.exe"
TMP = pathlib.Path(tempfile.mkdtemp(prefix="berth-lines-"))
failures = []


class Image:
    def __init__(self, path):
        d = path.read_bytes()
        self.off = struct.unpack_from("<I", d, 10)[0]
        self.w, h = struct.unpack_from("<ii", d, 18)
        self.h, self.d = -h, d

    def at(self, x, y):
        p = self.off + (y * self.w + x) * 4
        return self.d[p + 2], self.d[p + 1], self.d[p]


def run(name, conf, lines):
    (TMP / f"{name}.conf").write_text("shell = cmd\n" + conf, encoding="utf-8")
    script = TMP / f"{name}.txt"
    script.write_text("\n".join(lines) + "\n", encoding="utf-8")
    code = subprocess.run([str(EXE), "--config", str(TMP / f"{name}.conf"), "--script", str(script)],
                          timeout=120).returncode
    log = pathlib.Path(str(script) + ".log").read_text(errors="replace")
    if code or "FAIL" in log:
        failures.append(f"{name}: script failed\n{log}")
    return log


# ------------------------------------------------------------------ dividers
def far(a, b):
    return sum(abs(i - j) for i, j in zip(a, b)) > 12


def dividers():
    """A split to the right, then that half split downwards. Walk each divider to
    both of its ends: the pixel after the last one must be a line or the edge."""
    for tabs in ("top", "bottom", "left"):
        for line in ("on", "card"):
            for status in ("on", "off"):
                for style in ("soft", "flat"):
                    name = f"div-{tabs}-{line}-{status}-{style}"
                    shot = TMP / f"{name}.bmp"
                    run(name, f"tab_bar = {tabs}\ntab_line = {line}\nstatus_bar = {status}\n"
                              f"ui_style = {style}\ndivider = thick\ninactive_dim = off\n",
                        ["wait 600", "key Ctrl+Shift+D", "wait 400", "key Ctrl+Shift+E", "wait 700",
                         f"shot {shot}"])
                    if shot.exists():
                        check_dividers(name, Image(shot), tabs, line, status)


def check_dividers(name, im, tabs, line, status):
    bg = im.at(im.w // 4, im.h // 2)  # inside the left pane, away from text
    row = im.h * 4 // 5  # no text this low
    # the vertical divider: the first non-background run right of the left pane
    x = im.w // 4
    while x < im.w - 1 and not far(im.at(x, row), bg):
        x += 1
    color = im.at(x + 1, row)
    if not far(color, bg):
        failures.append(f"{name}: no vertical divider found")
        return
    x += 1

    def run_end(px, py, dx, dy):
        """The first pixel past the divider, or None at the window's edge."""
        while 0 <= px + dx < im.w and 0 <= py + dy < im.h:
            px, py = px + dx, py + dy
            if far(im.at(px, py), color):
                return px, py
        return None

    def check_end(what, stop, dx, dy):
        if stop is None:
            return  # the window's edge
        px, py = stop
        # a crossing line of the divider's own color: the walk went through it
        for back in range(1, 3):
            bx, by = px - dx * back, py - dy * back
            side = [(bx + dy * k, by + dx * k) for k in (-12, 12)]
            if any(0 <= sx < im.w and 0 <= sy < im.h and not far(im.at(sx, sy), color) for sx, sy in side):
                return
        # past the end there must be a line crossing our path (a pixel or two of
        # non-background), never plain background
        near = [im.at(min(max(px + dx * i, 0), im.w - 1), min(max(py + dy * i, 0), im.h - 1))
                for i in range(2)]
        if not any(far(c, bg) for c in near):
            failures.append(f"{name}: {what} divider stops in the open at {stop} of {im.w}x{im.h}")

    check_end("vertical (top)", run_end(x, row, 0, -1), 0, -1)
    # with the bottom tab bar the divider ends on that bar's line, if there is one
    check_end("vertical (bottom)", run_end(x, row, 0, 1), 0, 1)

    # the horizontal divider, in the right half
    col = (x + im.w) // 2
    found = next((y + 1 for y in range(im.h * 3 // 10, im.h * 7 // 10)
                  if all(not far(im.at(col, y + k), color) for k in range(3))), None)
    if found is None:
        failures.append(f"{name}: no horizontal divider found")
        return
    check_end("horizontal (right)", run_end(col, found, 1, 0), 1, 0)


# ------------------------------------------------------------------ box drawing
def arms(cp):
    """left, right, up, down from the Unicode name; 0 none, 1 light, 2 heavy, 3 double."""
    name = unicodedata.name(chr(cp)).replace("BOX DRAWINGS ", "")
    weights = {"LIGHT": 1, "SINGLE": 1, "HEAVY": 2, "DOUBLE": 3}
    sides = {"LEFT": "l", "RIGHT": "r", "UP": "u", "DOWN": "d", "HORIZONTAL": "lr", "VERTICAL": "ud"}
    out = dict.fromkeys("lrud", 0)
    first = None
    for part in name.split(" AND "):
        words = part.split()
        weight = next((weights[w] for w in words if w in weights), first)
        first = first or weight
        for w in words:
            for side in sides.get(w, ""):
                out[side] = weight
    return out["l"], out["r"], out["u"], out["d"]


DASHED = set(range(0x2504, 0x250C)) | set(range(0x254C, 0x2550))
DIAGONAL = {0x2571, 0x2572, 0x2573}
PER_ROW = 16


def boxes():
    chars = [chr(c) for c in range(0x2500, 0x2580)]
    text = TMP / "boxes.txt"
    # every character on every other column of every other row, so none touch
    rows = [" ".join(chars[i:i + PER_ROW]) for i in range(0, len(chars), PER_ROW)]
    text.write_text("\r\n\r\n".join(rows) + "\r\n", encoding="utf-8", newline="")
    for line_height, spacing, size in ((100, 0, 11), (110, 0, 11), (150, 1, 11), (130, 0, 16)):
        name = f"box-{line_height}-{spacing}-{size}"
        shot = TMP / f"{name}.bmp"
        log = run(name, f"line_height = {line_height}\nletter_spacing = {spacing}\nfont_size = {size}\n"
                        "padding = 0\ntab_single = hide\nstatus_bar = off\nantialias = grayscale\n",
                  ["size 1400 900", "wait 600", "type @echo off & chcp 65001 >nul & cls",
                   "key Enter", "wait 700", f"type type {text}".replace("\\", "\\\\"), "key Enter",
                   "wait 900", "info", f"shot {shot}"])
        cell = next((w.split("=")[1] for w in log.split() if w.startswith("cell=")), None)
        if cell and shot.exists():
            check_boxes(name, Image(shot), *map(int, cell.split("x")))


def check_boxes(name, im, cw, ch):
    bg = im.at(im.w - 3, im.h - 3)

    def lit(x, y):
        return sum(abs(i - j) for i, j in zip(im.at(x, y), bg)) > 90

    # find the row of the first line: U+2500 in cell column 0
    top = next((r for r in range(0, im.h // ch)
                if all(lit(x, r * ch + ch // 2) for x in range(cw))), None)
    if top is None:
        failures.append(f"{name}: the characters are not on screen")
        return
    bad = []
    for cp in range(0x2500, 0x2580):
        i = cp - 0x2500
        x0, y0 = (i % PER_ROW) * 2 * cw, (top + 2 * (i // PER_ROW)) * ch
        cell = {(x, y) for x in range(cw) for y in range(ch) if lit(x0 + x, y0 + y)}
        if cp in DIAGONAL:
            if len(cell) < min(cw, ch):
                bad.append(f"U+{cp:04X} empty")
            continue
        left, right, up, down = arms(cp)
        for side, weight, edge in (
                ("left", left, [y for x, y in cell if x == 0]),
                ("right", right, [y for x, y in cell if x == cw - 1]),
                ("up", up, [x for x, y in cell if y == 0]),
                ("down", down, [x for x, y in cell if y == ch - 1])):
            if cp in DASHED:
                continue  # dashes leave a gap at one end by design
            strokes = sum(1 for v in edge if v - 1 not in edge)
            want = 2 if weight == 3 else 1 if weight else 0
            if strokes != want:
                bad.append(f"U+{cp:04X} {chr(cp)} {side}: {strokes} strokes at the edge, want {want}")
            elif weight in (1, 2):
                # centred where every other line is, so neighbours meet
                middle = (min(edge) + max(edge)) // 2
                centre = (ch if side in ("left", "right") else cw) // 2
                if abs(middle - centre) > 0:
                    bad.append(f"U+{cp:04X} {chr(cp)} {side}: off centre by {middle - centre}")
        if cp in DASHED and not cell:
            bad.append(f"U+{cp:04X} empty")
    if bad:
        failures.append(f"{name} (cell {cw}x{ch}): {len(bad)} faults, e.g.\n    " + "\n    ".join(bad[:8]))


dividers()
boxes()
for f in failures:
    print("FAIL", f)
if not failures:
    shutil.rmtree(TMP, ignore_errors=True)
print(f"{len(failures)} failures" + (f"; screenshots in {TMP}" if failures else ""))
sys.exit(1 if failures else 0)
