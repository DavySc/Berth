# Porting Berth to Linux and Android: scope and first steps

Scoping from reading the source; nothing here has been built on either platform.

## Portable now
The 21 modules listed as pure in `tests/layering.py` (layout, frame, session, wire, workspace, keymap,
search, copymode, settings, and so on) include only C and libghostty-vt. The unit, sim, fuzz and
layering stages should run on Linux once libghostty-vt is built for it (vendor is
`x86_64-windows-gnu` only today).

## Windows-specific, and the replacement
| Layer | Windows | Linux | Android |
| --- | --- | --- | --- |
| pty.c | ConPTY, job object | forkpty, setsid, process-group kill | POSIX pty, shell shipped in the APK |
| link.c, host.c, queue.c | named pipe with DACL, `--host` process | unix socket 0600 + SO_PEERCRED, forked daemon | no long-lived daemon; see below |
| gpu.c, cell.hlsl | D3D11 | Vulkan or GL ES 3 | GL ES 3 / Vulkan |
| glyph.c | GDI + Uniscribe | FreeType + HarfBuzz into the same atlas | same, NDK/system fonts |
| main.c, input.c, mouse.c | Win32 | SDL3 (or GLFW) first | SDL3 / GameActivity, touch + IME is new UI |
| script.c, tests/ui | hidden Win32 windows | headless/software render | instrumented tests |

## First two steps (Linux)
1. **Portable build.** Add a build that compiles the pure modules and their tests on Linux (zig cc or
   cmake), with libghostty-vt cross-built per target. Run layering, unit, sim, fuzz in CI.
2. **Platform seams.** Put `pty_*`, `link_*` and a thread/lock shim behind small interfaces so
   `pty.c` and `link.c` get POSIX implementations; get `host` running headless on Linux and port
   `tests/sessions.py`. This is where "sessions survive window close" is proven on Linux.
Later: `gfx_*` + `font_*` + `window_*` interfaces, then the window.

## Android (deferred by Davy, 2026-12-21)
No Android work until Davy says otherwise; the notes below are kept for when it resumes.

A background host does not survive Android's process killing. Realistic options: (a) local shell in
the app, sessions only while a foreground service lives; (b) remote client to a Berth host on
another machine. (b) is closest to Rex on iOS but needs a network transport and auth, which
`rex-lessons.md` put out of scope. Decision needed before any Android work.

## Open decisions
Android model (a or b); SDL3 vs per-platform windows; Wayland-only vs X11 too.
