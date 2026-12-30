"""setup.py --game <folder, .iso or .zip> --base <install folder>: from your own game copy to a playable PC version.

The launcher runs this. It works without administrator rights, writes only inside the install folder and never changes
the game copy. Every finished step leaves a stamp in <base>/state, so an interrupted run continues where it stopped.
Lines that start with ## are for the launcher:  ##step <name>  ##pct <0..1 of this step>  ##fail <message>  ##done
"""
import argparse, ctypes, glob, hashlib, json, os, re, shutil, struct, subprocess, sys, tarfile, time, urllib.request, zipfile

GH = "https://github.com/"
FILES = {  # name: (address, sha256)
    "llvm.zip": (GH + "mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-x86_64.zip",
                 "3a8a99a53ba23f48e8f9c41214e3170a97aeb1b0b7d9dd2eb4e2c514669a2797"),
    "xwin.tgz": (GH + "Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-x86_64-pc-windows-msvc.tar.gz",
                 "96e83665ef5c1406aabd0be603a8d08e67e604f36fda630b6807ee948a614e26"),
    "7zr.exe": (GH + "ip7z/7zip/releases/download/26.00/7zr.exe",
                "4bec0bc59836a890a11568b58bd12a3e7b23a683557340562da211b6088058ba"),
    "rpcs3.7z": (GH + "RPCS3/rpcs3-binaries-win/releases/download/build-1d1f4711ccb33c471c3ea97f2079242e16aeced4/"
                 "rpcs3-v0.0.44-20787-1d1f4711_win64_msvc.7z",
                 "36a28cf5cc578d8444217f1e789cf3e519b14c09ec0f0c39f1efada12611009c"),
    "english.zip": (GH + "srwogs2ndeng/og2-translation/releases/download/v1.0.24/og2-english-patch.zip",
                    "c506237296103108310b29b915ff10369b6f2bb44f0f0def583ef4f2637db9f1"),
}
PIP = ["cmake==4.5.2", "ninja==1.13.2", "cryptography==51.0.1", "capstone==5.0.9"]
# Sizes of the unmodified files of BLJS10133.
SIZES = {"EBOOT.BIN": 14147488, "PSARC/Battle.psarc.sdat": 1616454320, "PSARC/Common.psarc.sdat": 292498512,
         "PSARC/General2d.psarc.sdat": 654157632, "PSARC/General3d.psarc.sdat": 1069546080,
         "PSARC/Logic.psarc.sdat": 26494784, "PSARC/Movie.psarc": 3168032897, "PSARC/PsarcList.bin": 180,
         "PSARC/Sound.psarc": 1470466681}
ELF_JA, ELF_EN = "7120f59ccbbcab9c540a3424436d656d514fb0c81e51b4556f954f233c2a6500", "cd834ce2f03ab664191d3ce612cda8edc86bfce83f95df5b5debbf516f1ca04a"  # sha256 of the decrypted game program, before and after the translation
NOWIN = 0x08000000


class Stop(Exception):
    """A problem the player can act on; the text is shown in the launcher."""


def tell(*a):
    print("##" + " ".join(map(str, a)), flush=True)


def pct(x):
    tell("pct", "%.4f" % min(1, max(0, x)))


def run(cmd, cwd=None, env=None, on_line=None):
    cmd = [str(c) for c in cmd]
    print("$", " ".join(os.path.basename(c) if os.path.isabs(c) else c for c in cmd), flush=True)
    p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                         creationflags=NOWIN, text=True, encoding="utf-8", errors="replace")
    for line in p.stdout:
        if on_line:
            on_line(line)
        print(line, end="", flush=True)
    if p.wait():
        raise RuntimeError("%s ended with code %s" % (os.path.basename(cmd[0]), p.returncode))


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while b := f.read(1 << 20):
            h.update(b)
    return h.hexdigest()


# ---------------------------------------------------------------- the player's game copy

class Iso:
    """Reads a decrypted PS3 disc image (ISO 9660, Joliet names), also straight out of a .zip."""

    def __init__(self, f):
        self.f = f
        self.files = {}
        for lba in range(16, 64):
            d = self.at(lba, 2048)
            if d[1:6] != b"CD001" or d[0] == 255:
                break
            if d[0] == 2 or (d[0] == 1 and not self.files):
                self.files, self.wide = {}, d[0] == 2
                self.walk(struct.unpack(">I", d[162:166])[0], struct.unpack(">I", d[170:174])[0], "")
        if not self.files:
            raise Stop("This file is not a PS3 disc image.")

    def at(self, lba, n):
        self.f.seek(lba * 2048)
        return self.f.read(n)

    def walk(self, lba, size, path):
        d, o = self.at(lba, size), 0
        while o < len(d):
            n = d[o]
            if not n:
                o = (o // 2048 + 1) * 2048
                continue
            ext, length = struct.unpack(">I", d[o + 6:o + 10])[0], struct.unpack(">I", d[o + 14:o + 18])[0]
            raw = d[o + 33:o + 33 + d[o + 32]]
            if raw not in (b"\0", b"\1"):
                name = raw.decode("utf-16-be" if self.wide else "latin1").split(";")[0]
                if d[o + 25] & 2:
                    self.walk(ext, length, path + name + "/")
                else:  # a file over 4 GB has several records
                    self.files.setdefault(path + name, []).append((ext, length))
            o += n

    def size(self, name):
        return sum(n for _, n in self.files.get(name, []))

    def head(self, name, n):
        return self.at(self.files[name][0][0], n)

    def order(self, name):  # reading forward only keeps a .zip fast
        return self.files[name][0][0]

    def copy(self, name, dst, moved):
        with open(dst + ".part", "wb") as w:
            for ext, left in self.files[name]:
                self.f.seek(ext * 2048)
                while left:
                    b = self.f.read(min(left, 8 << 20))
                    if not b:
                        raise Stop("The disc image ends too early. Copy it again from your disc.")
                    w.write(b)
                    left -= len(b)
                    moved(len(b))
        os.replace(dst + ".part", dst)


class Zipped:
    """A .zip that holds the game folder itself."""

    def __init__(self, z, top):
        self.z, self.files = z, {i.filename[len(top):]: i for i in z.infolist() if i.filename.startswith(top) and not i.is_dir()}

    def size(self, name):
        return self.files[name].file_size if name in self.files else 0

    def head(self, name, n):
        with self.z.open(self.files[name]) as f:
            return f.read(n)

    def order(self, name):
        return self.files[name].header_offset

    def copy(self, name, dst, moved):
        with self.z.open(self.files[name]) as r, open(dst + ".part", "wb") as w:
            while b := r.read(8 << 20):
                w.write(b)
                moved(len(b))
        os.replace(dst + ".part", dst)


def from_zip(path):
    try:
        z = zipfile.ZipFile(path)
    except zipfile.BadZipFile:
        raise Stop("This .zip file is damaged or incomplete.")
    for i in z.infolist():
        if i.filename.replace("\\", "/").endswith("PS3_GAME/USRDIR/EBOOT.BIN"):
            return Zipped(z, i.filename[:-len("PS3_GAME/USRDIR/EBOOT.BIN")])
    iso = [i for i in z.infolist() if i.filename.lower().endswith(".iso")]
    if not iso:
        raise Stop("There is no PS3 game in this .zip file.")
    return Iso(z.open(max(iso, key=lambda i: i.file_size)))


class Folder:
    def __init__(self, path):
        self.files = {}
        up = os.path.dirname(path)
        for base in (path, up, os.path.dirname(up)):
            if os.path.isfile(os.path.join(base, "PS3_GAME", "USRDIR", "EBOOT.BIN")):
                self.root = base
                break
        else:
            hits = [h for n in ("*", "*/*", "*/*/*")
                    for h in glob.glob(os.path.join(glob.escape(path), n, "PS3_GAME", "USRDIR", "EBOOT.BIN"))]
            if not hits:
                raise Stop("No PS3 game was found there. Choose the folder that contains PS3_GAME.")
            self.root = os.path.dirname(os.path.dirname(os.path.dirname(hits[0])))
        for d, _, fs in os.walk(self.root):
            for f in fs:
                p = os.path.join(d, f)
                self.files[os.path.relpath(p, self.root).replace("\\", "/")] = p

    def size(self, name):
        return os.path.getsize(self.files[name]) if name in self.files else 0

    def head(self, name, n):
        with open(self.files[name], "rb") as f:
            return f.read(n)

    def order(self, name):
        return 0

    def copy(self, name, dst, moved):
        with open(self.files[name], "rb") as r, open(dst + ".part", "wb") as w:
            while b := r.read(8 << 20):
                w.write(b)
                moved(len(b))
        os.replace(dst + ".part", dst)


def open_game(path):
    if os.path.isfile(path):
        if not path.lower().endswith((".iso", ".zip")):
            raise Stop("Choose the folder that contains PS3_GAME, or an .iso or .zip file.")
        g = from_zip(path) if path.lower().endswith(".zip") else Iso(open(path, "rb"))
    elif os.path.isdir(path):
        g = Folder(path)
    else:
        raise Stop("The game copy is no longer there: %s" % path)
    sfo = "PS3_GAME/PARAM.SFO"
    if sfo not in g.files or b"BLJS10133" not in g.head(sfo, 4096):
        raise Stop("This is a different game. The PC version needs 2nd Super Robot Wars Original Generation for PS3, disc BLJS10133.")
    for name, size in SIZES.items():
        have, short = g.size("PS3_GAME/USRDIR/" + name), name.split("/")[-1]
        if not have:
            raise Stop("The game copy is incomplete: %s is missing." % short)
        if have != size:
            raise Stop("%s is not the original file. Use an unmodified copy of your disc, not one that is already translated." % short)
    if g.head("PS3_GAME/USRDIR/EBOOT.BIN", 4) != b"SCE\0":
        raise Stop("This copy is still encrypted. Use a decrypted copy of your disc, like the ones RPCS3 plays.")
    return g


# ---------------------------------------------------------------- steps

def fetch(name, a, b):
    """Download into tools/dl, resuming a partial file. a, b: this file's part of the step's progress."""
    url, want = FILES[name]
    dst = os.path.join(DL, name)
    part = dst + ".part"
    if os.path.exists(dst) and sha(dst) == want:
        pct(b)
        return dst
    for attempt in range(4):
        try:
            have = os.path.getsize(part) if os.path.exists(part) else 0
            q = urllib.request.Request(url, headers={"User-Agent": "og2-pc-port", **({"Range": "bytes=%d-" % have} if have else {})})
            with urllib.request.urlopen(q, timeout=60) as r:
                if have and r.status != 206:
                    have = 0
                total = have + int(r.headers.get("Content-Length") or 0)
                with open(part, "ab" if have else "wb") as w:
                    while c := r.read(1 << 18):
                        w.write(c)
                        have += len(c)
                        pct(a + (b - a) * have / max(total, 1))
        except OSError as e:
            if getattr(e, "code", 0) == 416:
                os.remove(part)
            print("download:", name, e, flush=True)
            time.sleep(3 * (attempt + 1))
            continue
        if sha(part) == want:
            os.replace(part, dst)
            return dst
        os.remove(part)
    raise Stop("A download failed (%s). Check the internet connection, then continue." % name)


def unzip(z, dst, keep=lambda name: True):
    """Extract without the archive's top folder."""
    for i in z.infolist():
        name = i.filename.split("/", 1)[-1]
        if not i.is_dir() and keep(name):
            p = os.path.join(dst, name)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with z.open(i) as r, open(p, "wb") as w:
                shutil.copyfileobj(r, w, 1 << 20)


def step_tools():
    unzip(zipfile.ZipFile(fetch("llvm.zip", 0, .22)), LLVM, re.compile(
        r"(bin/((clang-23|ld\.lld|llvm-ar|llvm-lib|llvm-rc)\.exe|[^/]*\.dll)|lib/clang/.*)$").match)
    for src, dst in (("clang-23", "clang-cl"), ("ld.lld", "lld-link")):
        shutil.copy2(os.path.join(LLVM, "bin", src + ".exe"), os.path.join(LLVM, "bin", dst + ".exe"))
    pct(.3)
    # Microsoft's C++ and Windows headers and libraries, from Microsoft (licence accepted in the launcher)
    with tarfile.open(fetch("xwin.tgz", .3, .31)) as t:
        m = next(m for m in t if m.name.endswith("xwin.exe"))
        with t.extractfile(m) as r, open(os.path.join(TOOLS, "xwin.exe"), "wb") as w:
            shutil.copyfileobj(r, w)
    shutil.rmtree(MSVC, ignore_errors=True)
    cache = os.path.join(TOOLS, "xwin-cache")
    run([os.path.join(TOOLS, "xwin.exe"), "--accept-license", "--arch", "x86_64", "--variant", "desktop", "--cache-dir", cache,
         "splat", "--use-winsysroot-style", "--preserve-ms-arch-notation", "--disable-symlinks", "--output", MSVC])
    shutil.rmtree(cache, ignore_errors=True)
    pct(.75)
    run([sys.executable, "-m", "pip", "install", "--disable-pip-version-check", "--no-warn-script-location", "--only-binary", ":all:", *PIP])
    seven = fetch("7zr.exe", .85, .86)
    run([seven, "x", "-y", "-o" + RPCS3, fetch("rpcs3.7z", .86, .93)])
    pct(.96)
    shutil.rmtree(TR, ignore_errors=True)
    unzip(zipfile.ZipFile(fetch("english.zip", .96, .98)), TR)


def link(src, dst):
    """A second name for the same data when both are on one drive (uses no space), otherwise a copy."""
    if os.path.exists(dst):
        return
    try:
        os.link(src, dst)
    except OSError:
        shutil.copyfile(src, dst)


def step_copy():
    """disc: the files the translation starts from. disc_en: the files the game plays from."""
    todo = []
    for name in GAME.files:
        if name.startswith("PS3_GAME/") or name == "PS3_DISC.SFB":
            todo.append((name, DISC if name.endswith((".psarc.sdat", "EBOOT.BIN")) else EN))
    if "PS3_UPDATE/PS3UPDAT.PUP" in GAME.files:
        todo.append(("PS3_UPDATE/PS3UPDAT.PUP", DISC))
    todo.sort(key=lambda t: GAME.order(t[0]))
    total, done = sum(GAME.size(n) for n, _ in todo), [0]

    def moved(n):
        done[0] += n
        pct(done[0] / total)
    for name, root in todo:
        dst = os.path.join(root, name.replace("/", os.sep))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.exists(dst) and os.path.getsize(dst) == GAME.size(name):
            moved(GAME.size(name))
            continue
        if isinstance(GAME, Folder):
            try:
                os.link(GAME.files[name], dst)
                moved(GAME.size(name))
                continue
            except OSError:
                pass
        GAME.copy(name, dst, moved)
    # the translation reads its key from these two, and looks for them beside the archives
    for n in ("Movie.psarc", "PsarcList.bin"):
        link(os.path.join(EN, *PSARC, n), os.path.join(DISC, *PSARC, n))
    art = os.path.join(EN, "PS3_GAME", "PIC1.PNG")
    if os.path.exists(art):
        shutil.copyfile(art, os.path.join(BASE, "art.png"))


def hidden(cmd, done, limit, question=None):
    """Run a program on its own invisible desktop until done() is true or it ends.
    question: title of the Yes/No boxes that are answered with Yes (their left button)."""
    from ctypes import wintypes as W
    u, k = ctypes.WinDLL("user32", use_last_error=True), ctypes.WinDLL("kernel32", use_last_error=True)

    class SI(ctypes.Structure):
        _fields_ = [("cb", W.DWORD), ("a", W.LPWSTR), ("desk", W.LPWSTR), ("title", W.LPWSTR)] + \
            [("n%d" % i, W.DWORD) for i in range(8)] + [("show", W.WORD), ("r2", W.WORD), ("r3", ctypes.c_void_p),
                                                       ("i", W.HANDLE), ("o", W.HANDLE), ("e", W.HANDLE)]

    class PI(ctypes.Structure):
        _fields_ = [("p", W.HANDLE), ("t", W.HANDLE), ("pid", W.DWORD), ("tid", W.DWORD)]
    u.CreateDesktopW.restype = W.HANDLE
    u.CreateDesktopW.argtypes = [W.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p, W.DWORD, W.DWORD, ctypes.c_void_p]
    k.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, W.BOOL, W.DWORD, ctypes.c_void_p,
                                 W.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p]
    k.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]
    k.TerminateProcess.argtypes = [W.HANDLE, W.UINT]
    k.CloseHandle.argtypes = [W.HANDLE]
    desk = u.CreateDesktopW("og2_setup", None, None, 0, 0x10000000, None)
    si, pi = SI(), PI()
    si.cb, si.desk = ctypes.sizeof(si), "og2_setup" if desk else None
    print("$ (hidden)", os.path.basename(cmd[0]), *cmd[1:], flush=True)
    line = ctypes.create_unicode_buffer(subprocess.list2cmdline(cmd))
    if not k.CreateProcessW(None, line, None, None, False, 0, None, os.path.dirname(cmd[0]), ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    if question and desk:
        u.SetThreadDesktop.argtypes, u.FindWindowW.restype = [W.HANDLE], W.HWND
        u.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
        for n in ("IsWindowEnabled", "GetDpiForWindow"):
            getattr(u, n).argtypes = [W.HWND]
        u.GetWindowRect.argtypes = u.ClientToScreen.argtypes = [W.HWND, ctypes.c_void_p]
        u.SetThreadDesktop(desk)

    def answer():
        busy = u.FindWindowW(None, "Loading games")  # this one blocks the question while it is open
        if busy:
            u.PostMessageW(busy, 0x10, 0, 0)
        box = u.FindWindowW(None, question)
        if box and u.IsWindowEnabled(box):
            r, o, k = W.RECT(), W.POINT(0, 0), u.GetDpiForWindow(box) / 96
            u.GetWindowRect(box, ctypes.byref(r))
            u.ClientToScreen(box, ctypes.byref(o))
            if r.right - r.left > 300 * k:
                at = int(r.bottom - 31 * k - o.y) << 16 | int(r.right - 138 * k - o.x)  # the Yes button
                for m, w in ((0x200, 0), (0x201, 1), (0x202, 0)):
                    u.PostMessageW(box, m, w, at)
                    time.sleep(.1)
    end = time.time() + limit
    try:
        while time.time() < end:
            ended = k.WaitForSingleObject(pi.p, 500) == 0
            if question and desk:
                answer()
            if done():
                time.sleep(1)
                return True
            if ended:
                return done()
        return False
    finally:
        k.TerminateProcess(pi.p, 0)
        k.WaitForSingleObject(pi.p, 5000)
        k.CloseHandle(pi.p)
        k.CloseHandle(pi.t)


def step_decrypt():
    """RPCS3 opens the game program, and the PS3 system software that holds the sound decoder."""
    exe, cfg = os.path.join(RPCS3, "rpcs3.exe"), os.path.join(RPCS3, "portable", "GuiConfigs")
    os.makedirs(cfg, exist_ok=True)
    with open(os.path.join(cfg, "CurrentSettings.ini"), "w") as f:
        f.write("[main_window]\ninfoBoxEnabledInstallPUP=false\ninfoBoxEnabledWelcome=false\n\n[Meta]\ncheckUpdateStart=false\n"
                "useRichPresence=false\nattachCommandLine=false\n\n[Localization]\nlanguage=en\n")
    elf, tmp = os.path.join(BASE, "work", "EBOOT.elf"), os.path.join(BASE, "work", "rpcs3-in")
    os.makedirs(tmp, exist_ok=True)
    good = lambda p: os.path.exists(p) and os.path.getsize(p) == 14145056 and sha(p) == ELF_JA
    if not good(elf):
        src, out = os.path.join(tmp, "EBOOT.BIN"), os.path.join(tmp, "EBOOT.elf")
        shutil.copyfile(os.path.join(DISC, "PS3_GAME", "USRDIR", "EBOOT.BIN"), src)
        if not hidden([exe, "--decrypt", src], lambda: good(out), 180):
            raise Stop("RPCS3 could not open the game program. The copy of EBOOT.BIN may be damaged.")
        os.replace(out, elf)
    pct(.3)
    if not os.path.exists(PIC):
        pup = os.path.join(DISC, "PS3_UPDATE", "PS3UPDAT.PUP")
        if not os.path.exists(pup):
            pup = os.path.join(BASE, "PS3UPDAT.PUP")
        if not os.path.exists(pup):
            raise Stop("NEEDPUP This copy has no PS3 system software. Download PS3UPDAT.PUP from playstation.com, then choose it here.")
        if not hidden([exe, "--installfw", pup], lambda: os.path.exists(PIC) and os.path.getsize(PIC) == 35131, 600, "RPCS3 Firmware Installer"):
            raise Stop("RPCS3 could not install the PS3 system software. PS3UPDAT.PUP may be damaged.")
    shutil.rmtree(tmp, ignore_errors=True)


def step_translate():
    from importlib import import_module
    sys.path[:0] = [os.path.join(TR, "tools"), TR]
    src, dst = os.path.join(DISC, *PSARC), os.path.join(EN, *PSARC)
    py = lambda *c: run([sys.executable, *c], cwd=TR)
    for d in ("work", "build/out", "build/en"):
        os.makedirs(os.path.join(TR, d), exist_ok=True)
    unlocked = os.path.join(TR, "unlocked")
    if not os.path.exists(unlocked):
        py("tools/jpvault.py", "unlock", src)
        open(unlocked, "w").close()
    PK, RO, AP = import_module("pack_psarc"), import_module("repack_override"), import_module("apply")
    one = {"General2d": "Dat/Window/WindowToolData/windowdataMain.wtd", "General3d": "Dat/Map/MapLandInfo/landinfo.mti"}
    at = 0
    for name, share in (("Logic", .1), ("Common", .2), ("General2d", .15), ("General3d", .2), ("Battle", .35)):
        new, mark = os.path.join(dst, name + ".psarc.sdat"), os.path.join(BASE, "state", "en-" + name)
        if os.path.exists(mark) and os.path.exists(new):
            at += share
            pct(at)
            continue
        sdat, psarc = os.path.join(TR, "work", name + ".psarc.sdat"), os.path.join(TR, "work", name + ".psarc")
        out = os.path.join(TR, "build", "out", name + ".psarc")
        link(os.path.join(src, name + ".psarc.sdat"), sdat)
        py("tools/decrypt_sdat.py", sdat, psarc)
        pct(at + share * .3)
        if name in ("Logic", "Common"):
            py("tools/extract_psarc.py", psarc, os.path.join(TR, "work", name))
        else:  # only the files that change
            with open(psarc, "rb") as f:
                d = f.read()
            h, e, b, _ = PK.parse(d)
            sheets = os.path.join(TR, "build", "worksheets", name)
            want = {one[name]} if name in one else {os.path.relpath(s, sheets)[:-5].replace("\\", "/").lower()
                                                    for s in glob.glob(os.path.join(sheets, "**", "*.json"), recursive=True)}
            for i, n in enumerate(PK.manifest_names(d, e, b, h["block_size"])):
                n = n.lstrip("/")
                if n in want or n.lower() in want:
                    p = os.path.join(TR, "work", name, *n.split("/"))
                    os.makedirs(os.path.dirname(p), exist_ok=True)
                    with open(p, "wb") as f:
                        f.write(PK.read_file(d, e, b, h["block_size"], i + 1))
            del d
        pct(at + share * .5)
        if name in one:
            py("tools/build_%s.py" % name.lower())
        else:
            AP.verify_pristine(name)
            py("tools/deploy.py", "apply", name)
            pct(at + share * .7)
            if name == "Battle":  # unchanged data stays as it is, changed files are appended
                shorten()
                root, files = os.path.join(TR, "build", "en", "Battle"), {}
                for f in glob.glob(os.path.join(root, "**", "*"), recursive=True):
                    if os.path.isfile(f):
                        with open(f, "rb") as r:
                            files["/" + os.path.relpath(f, root).replace("\\", "/")] = r.read()
                data = RO.repack_override(psarc, files)
                os.remove(psarc)
                with open(out, "wb") as f:
                    f.write(data)
                del data
                py("tools/encrypt_sdat.py", "wrap", sdat, out, out + ".sdat")
            else:
                py("tools/deploy.py", "pack", name)
        if os.path.exists(new):
            os.remove(new)
        shutil.move(out + ".sdat", new)
        open(mark, "w").close()
        for f in (out, psarc, sdat):
            if os.path.exists(f):
                os.remove(f)
        shutil.rmtree(os.path.join(TR, "work", name), ignore_errors=True)
        at += share
        pct(at)
    os.makedirs(os.path.join(TR, "_rollback"), exist_ok=True)
    os.makedirs(os.path.dirname(ELF), exist_ok=True)
    shutil.copyfile(os.path.join(BASE, "work", "EBOOT.elf"), os.path.join(TR, "_rollback", "EBOOT.elf.orig"))
    py("tools/build_eboot.py")
    shutil.copyfile(os.path.join(TR, "build", "EBOOT.patched.elf"), ELF)
    shutil.copyfile(os.path.join(TR, "build", "EBOOT.patched.BIN"), os.path.join(EN, "PS3_GAME", "USRDIR", "EBOOT.BIN"))
    if sha(ELF) != ELF_EN:
        raise RuntimeError("the translated program is not the expected one")


def shorten():
    """Nine battle quotes whose English is longer than its slot: shorter wording. [file, offset, slot bytes, text]"""
    root = os.path.join(TR, "build", "en", "Battle", "Dat", "Battle", "Message")
    with open(os.path.join(HERE, "short_quotes.json"), encoding="utf-8") as f:
        quotes = json.load(f)
    for name, off, slot, text in quotes:
        p, b = os.path.join(root, name + ".bmd"), text.encode()
        with open(p, "rb") as f:
            d = bytearray(f.read())
        if len(b) > slot or d[off:off + 3] != "\u300c".encode():
            raise RuntimeError("battle quote does not fit: " + name)
        d[off:off + slot] = b.ljust(slot, b"\0")
        with open(p, "wb") as f:
            f.write(d)


def step_generate():
    for d in ("recompiled", "spu", "spu_ext", "spu_jobs", "out"):
        shutil.rmtree(os.path.join(PORT, "game", d), ignore_errors=True)
    n = [0]

    def line(s):
        if s.startswith("=="):
            n[0] += 1
            pct(n[0] / 8)
    run([sys.executable, "-u", os.path.join(PORT, "game", "prepare.py")], on_line=line)


def memory_gb():
    class M(ctypes.Structure):
        _fields_ = [("n", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [("v%d" % i, ctypes.c_ulonglong) for i in range(7)]
    m = M()
    m.n = ctypes.sizeof(m)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
    return m.v0 / 2 ** 30


def step_build():
    game, build, b = os.path.join(PORT, "game"), os.path.join(PORT, "game", "build"), os.path.join(LLVM, "bin")
    scripts, root = os.path.join(os.path.dirname(sys.executable), "Scripts"), os.environ["SystemRoot"]
    env = dict(os.environ, PATH=os.pathsep.join([b, scripts, root + r"\System32", root]))
    f = lambda *p: os.path.join(*p).replace("\\", "/")
    flags = '--target=x86_64-pc-windows-msvc /winsysroot"%s" /EHsc -w' % f(MSVC)
    if not os.path.exists(os.path.join(build, "build.ninja")):
        shutil.rmtree(build, ignore_errors=True)
        run([os.path.join(scripts, "cmake.exe"), "-S", game, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_C_COMPILER=" + f(b, "clang-cl.exe"), "-DCMAKE_CXX_COMPILER=" + f(b, "clang-cl.exe"),
             "-DCMAKE_LINKER=" + f(b, "lld-link.exe"), "-DCMAKE_AR=" + f(b, "llvm-lib.exe"), "-DCMAKE_RC_COMPILER=" + f(b, "llvm-rc.exe"),
             "-DCMAKE_MAKE_PROGRAM=" + f(scripts, "ninja.exe"), "-DCMAKE_C_FLAGS=" + flags, "-DCMAKE_CXX_FLAGS=" + flags,
             '-DCMAKE_EXE_LINKER_FLAGS=/winsysroot:"%s" /manifest:no' % f(MSVC), "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
             "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DPS3RECOMP_DIR=" + f(PORT, "ps3recomp"), "-DPS3RECOMP_FFMPEG_RUNTIME=ON",
             "-DPS3RECOMP_FFMPEG_INCLUDE_DIR=" + f(PORT, "ffmpeg-headers")], env=env)

    def line(s):
        if m := re.match(r"\[(\d+)/(\d+)\]", s):
            pct(int(m[1]) / int(m[2]))
    jobs = max(1, min((os.cpu_count() or 2) - 1, int(memory_gb() / 2)))
    run([os.path.join(scripts, "ninja.exe"), "-C", build, "-j", jobs, "srwog2"], env=env, on_line=line)
    run([os.path.join(b, "clang-cl.exe"), "/nologo", "/O2", "/MT", "/D_CRT_SECURE_NO_WARNINGS", "--target=x86_64-pc-windows-msvc",
         "/winsysroot", MSVC, os.path.join(game, "launcher.c"), "/Fo" + os.path.join(build, "launcher.obj"),
         "/Fe" + os.path.join(build, "Play.exe"), "-fuse-ld=lld", "/link", "/SUBSYSTEM:WINDOWS", "user32.lib", "shell32.lib"], env=env)


def step_finish():
    play = os.path.join(BASE, "play")
    os.makedirs(play, exist_ok=True)
    for n in ("srwog2.exe", "Play.exe"):
        p = os.path.join(PORT, "game", "build", n)
        if os.path.exists(p):
            shutil.copyfile(p, os.path.join(play, n))
    ini = os.path.join(play, "game.ini")
    if not os.path.exists(ini):
        with open(ini, "w", encoding="utf-16") as f:
            f.write("[paths]\nroot=%s\n\n[video]\nfullscreen=0\n" % BASE)
    if KEEP:
        return
    # what the game needs stays: FFmpeg's decoder libraries and one firmware file
    for d, _, fs in os.walk(RPCS3, topdown=False):
        for n in fs:
            p = os.path.join(d, n)
            if p != PIC and not (d == RPCS3 and re.match(r"(av|sw).*\.dll$", n)):
                os.chmod(p, 0o600)
                os.remove(p)
        if not os.listdir(d):
            os.rmdir(d)
    os.remove(os.path.join(BASE, "work", "EBOOT.elf"))
    for p in (DISC, PORT, TR, TOOLS):
        shutil.rmtree(p, ignore_errors=True)


def main():
    global BASE, PORT, HERE, TOOLS, DL, LLVM, MSVC, RPCS3, TR, DISC, EN, PSARC, ELF, PIC, GAME, KEEP
    a = argparse.ArgumentParser()
    a.add_argument("--game", required=True)
    a.add_argument("--base")
    a.add_argument("--check", action="store_true", help="only look at the game copy")
    a.add_argument("--keep", action="store_true", help="keep the tools and build files")
    a.add_argument("--until", help="stop after this step (for tests)")
    a = a.parse_args()
    KEEP = a.keep
    GAME = open_game(os.path.abspath(a.game))
    if a.check:
        tell("ok")
        return
    BASE, HERE = os.path.abspath(a.base), os.path.dirname(os.path.abspath(__file__))
    PORT, TOOLS = os.path.dirname(HERE), os.path.join(BASE, "tools")
    DL, LLVM, MSVC = (os.path.join(TOOLS, n) for n in ("dl", "llvm", "msvc"))
    RPCS3, TR = os.path.join(BASE, "ext", "rpcs3"), os.path.join(BASE, "work", "translation")
    PSARC = ("PS3_GAME", "USRDIR", "PSARC")
    DISC, EN, ELF = os.path.join(BASE, "disc"), os.path.join(BASE, "disc_en"), os.path.join(BASE, "work", "en", "EBOOT_en.elf")
    PIC = os.path.join(RPCS3, "portable", "dev_flash", "sys", "external", "flashATRAC.pic")
    for d in (DL, os.path.join(BASE, "state"), os.path.join(BASE, "work")):
        os.makedirs(d, exist_ok=True)
    for name, f in (("tools", step_tools), ("copy", step_copy), ("decrypt", step_decrypt), ("translate", step_translate),
                    ("generate", step_generate), ("build", step_build), ("finish", step_finish)):
        mark = os.path.join(BASE, "state", name)
        tell("step", name)
        if not os.path.exists(mark):
            t = time.time()
            f()
            open(mark, "w").close()
            print("== %s took %.0f s" % (name, time.time() - t), flush=True)
        pct(1)
        if a.until == name:
            return
    tell("done")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    try:
        main()
    except Stop as e:
        tell("fail", e)
        sys.exit(2)
    except Exception as e:
        import traceback
        traceback.print_exc()
        sys.stderr.flush()
        full = getattr(e, "errno", 0) == 28 or getattr(e, "winerror", 0) == 112
        tell("fail", "The drive is full. Free some space, then continue." if full else "This step did not work: %s" % e)
        sys.exit(1)
