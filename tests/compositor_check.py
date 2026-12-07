r"""Does the Windows compositor freeze for half a second now and then?
python -I tests\compositor_check.py [seconds]
No window of its own and no berth: it times DwmFlush, one composed frame after
another. The result only means something with the screen on and you at it."""
import ctypes, ctypes.wintypes as W, sys, time

dwm, u, k = ctypes.WinDLL("dwmapi"), ctypes.WinDLL("user32"), ctypes.WinDLL("kernel32")
u.GetForegroundWindow.restype = W.HWND


class LastInput(ctypes.Structure):
    _fields_ = [("size", W.UINT), ("time", W.DWORD)]


def idle_seconds():
    li = LastInput(ctypes.sizeof(LastInput), 0)
    u.GetLastInputInfo(ctypes.byref(li))
    return ((k.GetTickCount() - li.time) & 0xFFFFFFFF) / 1000


seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 30
print(f"watching the compositor for {seconds:.0f} s ...", flush=True)
idle, front = idle_seconds(), bool(u.GetForegroundWindow())
start = last = time.perf_counter()
frames, stalls = [], []
while last - start < seconds:
    if dwm.DwmFlush():
        sys.exit("DwmFlush failed: no compositor to measure")
    now = time.perf_counter()
    frames.append((now - last) * 1000)
    if frames[-1] > 100:
        stalls.append(round(frames[-1]))
    last = now
frames.sort()
print(f"{len(frames)} frames, median {frames[len(frames) // 2]:.1f} ms, longest {frames[-1]:.0f} ms")
print(f"stalls over 100 ms: {len(stalls)}  {stalls[:12]}")
if not front or idle > 120:
    print(f"NOT VALID: nobody seems to be at the screen (last input {idle:.0f} s before the start"
          f"{'' if front else ', no window in front'}).")
else:
    print("valid: the screen was in use")
