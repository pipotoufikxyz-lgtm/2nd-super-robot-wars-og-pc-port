"""Read guest memory of the running port. from vmread import VM; VM().read(ea, n)"""
import ctypes as C, ctypes.wintypes as W, subprocess, struct
k = C.WinDLL("kernel32", use_last_error=True)
k.OpenProcess.restype = W.HANDLE
class MBI(C.Structure):
    _fields_ = [("b", C.c_uint64), ("ab", C.c_uint64), ("ap", W.DWORD), ("pi", W.WORD), ("s", C.c_uint64), ("st", W.DWORD), ("p", W.DWORD), ("t", W.DWORD)]
k.VirtualQueryEx.argtypes = [W.HANDLE, C.c_uint64, C.c_void_p, C.c_size_t]; k.VirtualQueryEx.restype = C.c_size_t
k.ReadProcessMemory.argtypes = [W.HANDLE, C.c_uint64, C.c_void_p, C.c_size_t, C.c_void_p]
class VM:
    def __init__(s, pid=None):
        if not pid:
            o = subprocess.check_output(["tasklist", "/fo", "csv", "/nh"], text=True, errors="replace")
            pid = [int(l.split('","')[1]) for l in o.splitlines() if l.lower().startswith('"srwog2')][0]
        s.h = k.OpenProcess(0x410, False, pid); a = 0; m = MBI(); s.base = None; seen = set()
        elf = open(r"..\work\en\EBOOT_en.elf", "rb").read(); ph = struct.unpack(">Q", elf[32:40])[0]
        off, va = struct.unpack(">QQ", elf[ph + 8:ph + 24]); want = elf[off + 0x240:off + 0x280]
        while k.VirtualQueryEx(s.h, a, C.byref(m), C.sizeof(m)):
            if m.ab and m.ab not in seen:
                seen.add(m.ab)
                if s.raw(m.ab + va + 0x240, 64) == want: s.base = m.ab
            if s.base: break
            a = m.b + m.s
        assert s.base, "guest memory not found"
    def raw(s, a, n):
        b = C.create_string_buffer(n); g = C.c_size_t()
        return b.raw if k.ReadProcessMemory(s.h, a, b, n, C.byref(g)) else None
    def read(s, ea, n):
        out = b""
        while n:
            c = min(n, 0x1000 - (ea & 0xfff)); r = s.raw(s.base + ea, c); out += r if r else b"\0" * c; ea += c; n -= c
        return out
