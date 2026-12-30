#!/usr/bin/env python3
"""sys_process_is_stack: thread stacks (0xD0000000 segment) and the main stack.

Compiles the function pulled verbatim out of ppu_sysprx.cpp."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / 'runtime/ppu/ppu_sysprx.cpp').read_text(encoding='utf-8', errors='replace')
m = re.search(r'static void sys_process_is_stack\(ppu_context\* ctx\)\n\{.*?\n\}\n', src, re.S)
if not m:
    sys.exit('FAIL: sys_process_is_stack not found')
HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
struct ppu_context { uint64_t gpr[32]; };
%s
int main() {
    static const struct { uint32_t a; unsigned want; } t[] = {
        {0xCFFFFFFFu, 0}, {0xD0000000u, 1}, {0xD00FFF80u, 1}, {0xDFFFFFFFu, 1},
        {0xE0000000u, 0}, {0x0FEFFF00u, 1}, {0x10000000u, 0}, {0x00010000u, 0},
        {0x40000000u, 0}, {0u, 0} };
    int bad = 0;
    for (auto& c : t) {
        ppu_context x{}; x.gpr[3] = c.a; sys_process_is_stack(&x);
        const bool ok = x.gpr[3] == c.want; bad += !ok;
        printf("[%%s] 0x%%08X -> %%llu\n", ok ? "PASS" : "FAIL", c.a, (unsigned long long)x.gpr[3]);
    }
    return bad != 0;
}
''' % m.group(0)
with tempfile.TemporaryDirectory() as d:
    cpp, exe = Path(d) / 't.cpp', Path(d) / 't.exe'
    cpp.write_text(HARNESS)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-o', str(exe), str(cpp)], check=True)
    r = subprocess.run([str(exe)]).returncode
print('PASS: sys_process_is_stack' if r == 0 else 'FAIL: sys_process_is_stack')
sys.exit(r)
