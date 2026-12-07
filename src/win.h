/* win.h - the one way to include windows.h.
 *
 * Thread: -.  Locks: -.  Owns: nothing. */
#ifndef BERTH_WIN_H
#define BERTH_WIN_H
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#endif
