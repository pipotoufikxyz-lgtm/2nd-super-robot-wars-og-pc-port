"""Run the port on a private desktop, muted, with scripted pad input and captures of its own frames.

  python run.py --tag boot --time 60 --every 60
  --pad "20:0x4000,25:0x0008"   button masks at seconds (START 8, UP 10, RIGHT 20, DOWN 40, LEFT 80, CROSS 4000, CIRCLE 2000)
  --set NAME=VALUE              extra environment switch (repeatable)
Everything of a run goes to port\\logs\\<tag>: out.log (stdout+stderr), frames, sheet.png.
A running game takes buttons from logs\\<tag>\\pad.txt and debug commands from logs\\<tag>\\dbg.txt (answers in dbg.txt.out).
"""
import argparse, ctypes as C, ctypes.wintypes as W, glob, os, shutil, time

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(here)
P = argparse.ArgumentParser()
P.add_argument("--tag", default="run")
P.add_argument("--time", type=float, default=40)
P.add_argument("--exe", default=os.path.join(here, "game", "build", "srwog2.exe"))
P.add_argument("--elf", default=os.path.join(root, "work", "EBOOT.elf"))
P.add_argument("--disc", default=os.path.join(root, "disc"))
P.add_argument("--pad", default="")
P.add_argument("--every", type=int, default=60, help="dump one of N frames")
P.add_argument("--dumps", type=int, default=60, help="maximum number of dumped frames")
P.add_argument("--set", action="append", default=[])
P.add_argument("--normal", action="store_true", help="normal priority, as a player runs it (default: below)")
P.add_argument("--en", action="store_true", help="the English program and its files")
a = P.parse_args()
if a.en:
    a.elf, a.disc = os.path.join(root, "work", "en", "EBOOT_en.elf"), os.path.join(root, "disc_en")
a.exe, a.elf, a.disc = map(os.path.abspath, (a.exe, a.elf, a.disc))  # the game starts in its run folder

out = os.path.join(here, "logs", a.tag)
shutil.rmtree(out, ignore_errors=True)
os.makedirs(out)
# one save/install/cache tree per game version
run = os.path.join(here, "run", "en" if a.disc.rstrip("\\/").endswith("_en") else "ja")
for d in ("dev_hdd0/game", "dev_hdd0/home/00000001/savedata", "dev_hdd1", "cache"):
    os.makedirs(os.path.join(run, d), exist_ok=True)

env = dict(os.environ)
env.update(PS3_MUTE="1", PS3_TITLE="srwog2", PS3_VFS_ROOT=a.disc, PS3_GAMEDATA_ROOT=run,
           PS3_HDD0_ROOT=os.path.join(run, "dev_hdd0"), PS3_HDD1_ROOT=os.path.join(run, "dev_hdd1"),
           PS3_EDAT_CACHE=os.path.join(run, "cache"),
           PS3RECOMP_FFMPEG_AVCODEC=os.path.join(root, "ext", "rpcs3", "avcodec-63.dll"),
           PS3RECOMP_FFMPEG_AVUTIL=os.path.join(root, "ext", "rpcs3", "avutil-61.dll"),
           PS3_DEV_FLASH=os.path.join(root, "ext", "rpcs3", "portable", "dev_flash"),
           PS3_VERBOSE="0",  # per-event log lines cost time and change the timing
           PS3_ENTER_BUTTON="circle",  # the game confirms with circle, so do the system dialogs
           RSX_CAP_FILE=os.path.join(out, "cap.go"), RSX_CAP_FP="1", RSX_CAP_DIR=os.path.join(out, "cap"),  # frame capture on demand
           GCM_FIFO_SEGMENT="0x8000",  # see NOTES.md, command ring
           SPU_INTERP_UNLIFTED="1",  # flashATRAC.pic is SPU code loaded at run time
           CELLMARK_DUMP=str(a.dumps), CELLMARK_DUMP_EVERY=str(a.every), CELLMARK_DUMP_DIR=out,
           PAD_FILE=os.path.join(out, "pad.txt"), PS3_DEBUG=os.path.join(out, "dbg.txt"))
if a.pad:
    env["PAD_SCRIPT"] = a.pad
for x in a.set:
    n, v = x.split("=", 1)
    env[n] = v

k = C.WinDLL("kernel32", use_last_error=True)
u = C.WinDLL("user32", use_last_error=True)


class SI(C.Structure):
    _fields_ = ([("cb", W.DWORD), ("r", W.LPWSTR), ("desk", W.LPWSTR), ("title", W.LPWSTR)]
                + [(n, W.DWORD) for n in ("x", "y", "xs", "ys", "xc", "yc", "fa", "flags")]
                + [("show", W.WORD), ("r2", W.WORD), ("r3", C.c_void_p), ("i", W.HANDLE), ("o", W.HANDLE), ("e", W.HANDLE)])


class PI(C.Structure):
    _fields_ = [("p", W.HANDLE), ("t", W.HANDLE), ("pid", W.DWORD), ("tid", W.DWORD)]


class SA(C.Structure):
    _fields_ = [("n", W.DWORD), ("sd", C.c_void_p), ("inherit", W.BOOL)]


class PM(C.Structure):
    _fields_ = [("cb", W.DWORD), ("pf", W.DWORD)] + [(n, C.c_size_t) for n in ("pw", "ws", "a", "b", "c", "d", "pfu", "ppfu")]


DESK = "srwog2_port"
u.CreateDesktopW.restype = W.HANDLE
u.CreateDesktopW.argtypes = [W.LPCWSTR, C.c_void_p, C.c_void_p, W.DWORD, W.DWORD, C.c_void_p]
desk = u.CreateDesktopW(DESK, None, None, 0, 0x10000000, None)
assert desk, C.get_last_error()
k.CreateFileW.restype = W.HANDLE
k.CreateFileW.argtypes = [W.LPCWSTR, W.DWORD, W.DWORD, C.c_void_p, W.DWORD, W.DWORD, W.HANDLE]
sa = SA(C.sizeof(SA), None, True)
log = k.CreateFileW(os.path.join(out, "out.log"), 0x4, 3, C.byref(sa), 2, 0x80, None)  # append access: both streams share it
nul = k.CreateFileW("NUL", 0x80000000, 3, C.byref(sa), 3, 0, None)
si = SI()
si.cb = C.sizeof(si)
si.desk = DESK
si.flags = 0x100
si.i, si.o, si.e = nul, log, log
pi = PI()
eb = C.create_unicode_buffer("\0".join("%s=%s" % q for q in env.items()) + "\0\0")
k.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, C.c_void_p, C.c_void_p, W.BOOL, W.DWORD, C.c_void_p, W.LPCWSTR, C.c_void_p, C.c_void_p]
cmd = C.create_unicode_buffer('"%s" "%s"' % (a.exe, a.elf))
# unicode environment, no console window, below normal priority unless --normal
ok = k.CreateProcessW(a.exe, cmd, None, None, True, 0x400 | 0x08000000 | (0 if a.normal else 0x4000), eb, run, C.byref(si), C.byref(pi))
assert ok, C.get_last_error()
k.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]
k.TerminateProcess.argtypes = [W.HANDLE, W.UINT]
k.GetExitCodeProcess.argtypes = [W.HANDLE, C.c_void_p]
k.GetProcessTimes.argtypes = [W.HANDLE] + [C.c_void_p] * 4
k.K32GetProcessMemoryInfo.argtypes = [W.HANDLE, C.c_void_p, W.DWORD]
disc_before = {f: os.stat(f).st_mtime for f in glob.glob(os.path.join(a.disc, "**"), recursive=True)}
t0 = time.time()
dead = False
while time.time() - t0 < a.time:
    if k.WaitForSingleObject(pi.p, 1000) == 0:
        dead = True
        break
q = [C.c_ulonglong() for _ in range(4)]
k.GetProcessTimes(pi.p, *[C.byref(z) for z in q])
m = PM()
m.cb = C.sizeof(m)
k.K32GetProcessMemoryInfo(pi.p, C.byref(m), m.cb)
e = W.DWORD()
k.GetExitCodeProcess(pi.p, C.byref(e))
el = time.time() - t0
print(("ended by itself, code %#x" % e.value) if dead else "still running, stopped by the test",
      "after %.0f s, cpu %.0f s, peak working set %d MB" % (el, (q[2].value + q[3].value) / 1e7, m.pw >> 20))
if not dead:
    k.TerminateProcess(pi.p, 0)
    k.WaitForSingleObject(pi.p, 5000)

disc_after = {f: os.stat(f).st_mtime for f in glob.glob(os.path.join(a.disc, "**"), recursive=True)}
if disc_after != disc_before:
    print("WARNING, the game folder changed:", sorted(set(disc_after.items()) ^ set(disc_before.items())))
frames = sorted(glob.glob(os.path.join(out, "*.bmp")))
if frames:
    from PIL import Image
    pick = [frames[i * (len(frames) - 1) // max(1, min(12, len(frames)) - 1)] for i in range(min(12, len(frames)))]
    sheet = Image.new("RGB", (4 * 480, (len(pick) + 3) // 4 * 270))
    for i, f in enumerate(pick):
        sheet.paste(Image.open(f).resize((480, 270)), (i % 4 * 480, i // 4 * 270))
    sheet.save(os.path.join(out, "sheet.png"))
    for f in frames:
        Image.open(f).save(f[:-3] + "png")
        os.remove(f)
print(len(frames), "frames in", out)
