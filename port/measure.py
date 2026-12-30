"""measure.py <tag> <seconds> <name>: perf.py between two pictures of the running game, plus what else used the CPU.
Pictures and text go to logs/<tag>/m_<name>.png and .txt; a number without its picture proves nothing."""
import sys, os, subprocess, shutil, time, ctypes as C
from ctypes import wintypes as W
from PIL import Image
os.chdir(os.path.dirname(os.path.abspath(__file__)))
tag, dur, name = sys.argv[1], sys.argv[2], sys.argv[3]
d = f"logs/{tag}/"
k = C.WinDLL("kernel32")


class PE(C.Structure):
    _fields_ = [("s", W.DWORD), ("u", W.DWORD), ("pid", W.DWORD), ("h", C.c_size_t), ("m", W.DWORD), ("n", W.DWORD),
                ("pp", W.DWORD), ("pr", W.LONG), ("f", W.DWORD), ("exe", C.c_char * 260)]


k.CreateToolhelp32Snapshot.restype = k.OpenProcess.restype = W.HANDLE
for f in ("Process32First", "Process32Next", "CloseHandle"):
    getattr(k, f).argtypes = [W.HANDLE] + ([C.c_void_p] if "32" in f else [])
k.GetProcessTimes.argtypes = [W.HANDLE] + [C.c_void_p] * 4


def procs():
    h = k.CreateToolhelp32Snapshot(2, 0); e = PE(); e.s = C.sizeof(PE); r = {}
    ok = k.Process32First(h, C.byref(e))
    while ok:
        p = k.OpenProcess(0x1000, 0, e.pid)
        if p:
            q = [C.c_ulonglong() for _ in range(4)]
            if k.GetProcessTimes(p, *[C.byref(x) for x in q]):
                r[e.pid] = (e.exe.decode(errors="replace"), (q[2].value + q[3].value) / 1e7)
            k.CloseHandle(p)
        ok = k.Process32Next(h, C.byref(e))
    k.CloseHandle(h); return r


def shot(n):
    subprocess.run([sys.executable, "ctl.py", tag, "-n", "1", "w0"], stdout=subprocess.DEVNULL)
    shutil.copy(d + "now.png", d + n); return Image.open(d + n).convert("RGB").resize((640, 360))


a = shot("m_a.png"); p0 = procs(); t0 = time.time()
txt = subprocess.run([sys.executable, "perf.py", tag, dur], capture_output=True, text=True).stdout
el = time.time() - t0; p1 = procs(); b = shot("m_b.png")
use = sorted(((v[1] - p0[i][1]) / el, v[0], i) for i, v in p1.items() if i in p0)[::-1]
txt += "processes: " + ", ".join(f"{n} {i} {c:.1f}" for c, n, i in use[:7]) + " cores\n"
o = Image.new("RGB", (1280, 360)); o.paste(a, (0, 0)); o.paste(b, (640, 0)); o.save(d + f"m_{name}.png")
open(d + f"m_{name}.txt", "w").write(txt); print(name + "\n" + txt)
