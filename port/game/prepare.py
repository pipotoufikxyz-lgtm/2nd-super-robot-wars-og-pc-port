"""prepare.py: generate all code that build.cmd needs from your own game and firmware files.

Reads   work/EBOOT.elf, work/en/EBOOT_en.elf, ext/rpcs3/portable/dev_flash/sys/external/flashATRAC.pic
Writes  port/game/out, recompiled, spu, spu_jobs, spu_ext (all ignored by git; never publish them)
"""
import json, os, shutil, struct, subprocess, sys

G = os.path.dirname(os.path.abspath(__file__)); os.chdir(G)
ROOT = os.path.dirname(os.path.dirname(G)); T = os.path.join(G, "..", "ps3recomp", "tools")
JA, EN = os.path.join(ROOT, "work", "EBOOT.elf"), os.path.join(ROOT, "work", "en", "EBOOT_en.elf")
PIC = os.path.join(ROOT, "ext", "rpcs3", "portable", "dev_flash", "sys", "external", "flashATRAC.pic")
TEXT_END, CODE_END = 0xC3DF64, 0xC45D18
# Code the translation adds behind the program: 24 pieces.
EXTRA = [(0xC45930, 0xC45950)] + [(a, a + 0x28) for a in range(0xC45960, 0xC45C80, 0x28)] + [
    (0xC45C80, 0xC45CA4), (0xC45CC0, 0xC45CE8), (0xC45CF0, 0xC45D18)]


def tool(name, *args):
    print("==", name, flush=True)
    subprocess.run([sys.executable, os.path.join(T, name), *map(str, args)], check=True)


for f in (JA, EN, PIC):
    if not os.path.isfile(f):
        sys.exit("missing: " + f)
for d in ("recompiled", "spu", "spu_ext"):
    if os.path.exists(d):
        sys.exit("%s already exists; remove it to generate it again" % d)
os.makedirs("out", exist_ok=True); os.makedirs("spu/images"); os.makedirs("spu_ext/atrac")

# 1. the game program
tool("find_functions.py", EN, "-o", "out/functions_all.json")
fn = json.load(open("out/functions_all.json"))
fn = fn.get("functions", fn) if isinstance(fn, dict) else fn
num = lambda v: int(v, 16) if isinstance(v, str) else v
fn = [(num(f["start"]), num(f["end"])) for f in fn if num(f["start"]) < TEXT_END] + EXTRA
json.dump([{"start": "0x%08X" % a, "end": "0x%08X" % b} for a, b in fn], open("out/functions_en.json", "w"))
tool("gen_imports.py", EN, "-o", "out/EBOOT.imports.json")
tool("ppu_lifter.py", EN, "--functions", "out/functions_en.json", "--hle-stubs", "out/EBOOT.imports.json",
     "--code-end", hex(CODE_END), "--chunks", 96, "-j", min(10, os.cpu_count() or 1), "-o", "recompiled")

# 2. the SPU programs: five ELF images, and the PSSG job module, which is raw code (runs at LS 0xA00)
tool("extract_spu_images.py", EN, "-o", "spu/images")
code = open(EN, "rb").read()[0xCD2180 - 0x10000:][:2560]
names = b"\0.text\0.shstrtab\0"; off = 0x100
shoff = (off + len(code) + len(names) + 15) & ~15
eh = b"\x7fELF\x01\x02\x01" + bytes(9) + struct.pack(">HHIIIIIHHHHHH", 2, 23, 1, 0xA00, 52, shoff, 0, 52, 32, 1, 40, 3, 2)
ph = struct.pack(">8I", 1, off, 0xA00, 0xA00, len(code), len(code), 5, 0x80)
sh = bytes(40) + struct.pack(">10I", 1, 1, 6, 0xA00, off, len(code), 0, 0, 0x80, 0)
sh += struct.pack(">10I", 7, 3, 0, 0, off + len(code), len(names), 0, 0, 1, 0)
with open("spu/images/spu_0005_at_00CD2180.elf", "wb") as f:
    f.write(((eh + ph).ljust(off, b"\0") + code + names).ljust(shoff, b"\0") + sh)
tool("build_spu_workloads.py", "--images", "spu/images", "--lifted", "spu", "--out", "spu/spu_workloads.c",
     "--constructor", "--merge-chunks", "--title", "srwog2")
print("== lift_jobs.py", flush=True)
subprocess.run([sys.executable, "lift_jobs.py"], check=True)

# 3. the ATRAC3 sound decoder from the firmware
tool("spu_lifter.py", "--auto-functions", PIC, "--reloc", "--merge-chunks", "--code-end", "0x54D0",
     "--symbol-prefix", "atrac_", "--output", "spu_ext/atrac")
subprocess.run([sys.executable, "make_atrac_reg.py", PIC], check=True)
print("Done. Next: build.cmd")