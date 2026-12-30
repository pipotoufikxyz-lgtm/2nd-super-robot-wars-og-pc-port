"""Hidden-desktop window tests: python win.py <pid> info | f11 | esc | altenter | sizing | close"""
import ctypes as C, sys, time
from ctypes import wintypes as W
u = C.WinDLL("user32", use_last_error=True)
u.OpenDesktopW.restype = W.HANDLE
u.SetThreadDesktop.argtypes = [W.HANDLE]
u.SetProcessDpiAwarenessContext.argtypes = [C.c_void_p]; u.SetProcessDpiAwarenessContext(C.c_void_p(-4))
d = u.OpenDesktopW("srwog2_port", 0, False, 0x1FF); assert d
assert u.SetThreadDesktop(d), C.get_last_error()
u.PostMessageW.argtypes = u.SendMessageW.argtypes = [W.HWND, W.UINT, C.c_size_t, C.c_ssize_t]
pid = int(sys.argv[1]); found = []
@C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
def cb(h, _):
    p = W.DWORD(); u.GetWindowThreadProcessId(h, C.byref(p))
    if p.value == pid and u.IsWindowVisible(h): found.append(h)
    return True
u.EnumDesktopWindows.argtypes = [W.HANDLE, C.c_void_p, W.LPARAM]
u.EnumDesktopWindows(d, cb, 0)
print("windows", len(found)); h = found[0]
def info(t):
    r, c = W.RECT(), W.RECT(); u.GetWindowRect(h, C.byref(r)); u.GetClientRect(h, C.byref(c))
    print(t, "window", (r.left, r.top, r.right, r.bottom), "client", c.right, c.bottom, "style %08x" % (u.GetWindowLongW(h, -16) & 0xffffffff))
for a in sys.argv[2:]:
    if a == "f11": u.PostMessageW(h, 0x100, 0x7A, 1)
    if a == "esc": u.PostMessageW(h, 0x100, 0x1B, 1)
    if a == "altenter": u.PostMessageW(h, 0x104, 0x0D, 1 | 1 << 29)
    if a == "close": u.PostMessageW(h, 0x10, 0, 0); print("close sent"); break
    time.sleep(1); info(a)
if "sizing" in sys.argv:
    u.SendMessageW.argtypes = [W.HWND, W.UINT, C.c_size_t, C.c_void_p]
    for edge, r in ((2, W.RECT(100, 100, 1716, 800)), (6, W.RECT(100, 100, 1000, 1039)), (4, W.RECT(100, 100, 916, 900))):
        v = u.SendMessageW(h, 0x214, edge, C.byref(r)); w, t = r.right - r.left - 16, r.bottom - r.top - 39
        print("sizing edge", edge, v, "client", w, t, "ratio %.3f" % (w / t))
