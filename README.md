# berth: a preference lab for your terminal

A small Windows terminal in C, built on libghostty-vt, made for finding out what
you like before you write your own. Change things while you use it, then record
your verdicts in [PREFERENCES.md](PREFERENCES.md).

## Run

```powershell
.\build.bat
```

```powershell
.\build\berth.exe
```

Needs Visual Studio with the C++ workload. `build.bat test` also runs the unit tests.
`check-screen.bat` measures frame pacing and latency on your screen.

## How to explore

1. **Ctrl+Shift+P** opens every setting and command. Type to filter, Left/Right
   changes a value while you watch.
2. **Try the four presets** first (Quiet, Familiar, Multiplexer, Agent
   dashboard). They are whole styles, so you learn your direction quickly.
3. **Ctrl+Shift+B** flips the last change back and forth. This is the quickest
   way to answer "which of these two?".
4. Run both demos from the palette: **fake coding agent** (status indicators) and
   **colors, styles and symbols** (themes and fonts).
5. **Ctrl+Shift+S** saves to `%APPDATA%\berth\berth.conf`. Editing that file
   updates a running berth. A preset replaces your settings (not font or shell),
   so save before trying one if you want to get back.

## Keys

| Action | Direct style | Leader style (tmux-like) |
| --- | --- | --- |
| New tab / close pane | Ctrl+Shift+T / W | leader c / x |
| Split right / down | Ctrl+Shift+D / E | leader v / s (or % / ") |
| Move between panes | Alt+arrows | leader h j k l or arrows |
| Resize pane | Alt+Shift+arrows | leader H J K L |
| Switch tab | Ctrl+Tab, Alt+1..9 | leader n / p / 1..9 |
| Zoom pane | Ctrl+Shift+Z | leader z |
| Jump to the pane that needs you | Ctrl+Shift+J | leader a |

Both styles: copy/paste Ctrl+Shift+C/V, font size Ctrl+= / - / 0 or Ctrl+wheel,
scroll Shift+PgUp/PgDn and Ctrl+Shift+Home/End, full screen F11. Drag to select
(Alt+drag for a block, double click word, triple click line); hold Shift to
select inside programs that use the mouse.

## Code map, in a sensible reading order

| File | What it teaches |
| --- | --- |
| `src/pane.c` | ConPTY, the two threads per terminal, libghostty callbacks, teardown |
| `src/render.c` | walking the render state into rectangles and glyphs; tabs, status bar |
| `src/glyph.c` | fonts, rasterizing once, the atlas cache, box characters |
| `src/gpu.c`, `src/cell.hlsl` | Direct3D 11: swap chain, one instanced draw, ClearType blending |
| `src/input.c` | Windows keys to ghostty's encoder, dead keys, AltGr, paste |
| `src/mouse.c` | selection, wheel, mouse reporting, divider dragging |
| `src/main.c` | window, tabs, splits, commands, settings file |
| `src/settings.c` | one table drives the palette and the config file |
| `src/layout.c`, `src/status.c` | pure logic: split tree, OSC 7501 records |

## Not here (on purpose)

A bundled ConPTY, sessions that survive closing the window,
OSC 7577 resume, a scripting pipe, ligatures, color emoji, inline IME
composition, search in scrollback, screen reader support. See
[NOTES.md](NOTES.md) for what has and has not been tested.
