#!/usr/bin/env python3
"""A callback runs on the TLS of the thread that makes it: the guest thread's
own, or one block per host thread, reused after that thread ends. Compiles the
real functions out of ppu_loader.cpp with an isolated function registry."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
s = (root / 'runtime/ppu/ppu_loader.cpp').read_text(encoding='utf-8')


def cut(first, last):
    a = s.index(first)
    return s[a:s.index(last, a)]


PRE = r'''
#include "ppu_context.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif
#define PPU_TLS_IMG 0x20000u
#define PPU_TLS_TP  (PPU_TLS_IMG + 0x7000u)
extern "C" uint8_t* vm_base; uint8_t* vm_base;
static uint32_t ppu_vm_size = 0x100000, g_tls_vaddr = 0x1000, g_tls_filesz = 8, g_tls_memsz = 0x340;
using ppu_fn = void (*)(ppu_context*);
static thread_local ppu_context* g_active_ctx;
static thread_local void (*g_trampoline_fn)(void*);
static uint32_t ppu_cb_stack_sp(const ppu_context*) { return 0x50000; }
static void ppu_opd_resolve(uint32_t opd, uint32_t* c, uint32_t* t) { *c = opd; *t = 0; }
static uint32_t vm_read32(uint32_t) { return 0; }
struct Fix { uint32_t opd, code, toc; }; static Fix s_opd_fixups[1]; static int s_opd_fixup_n;
static void guest(ppu_context* c);
static ppu_fn ppu_lookup(uint32_t c) { return c == 0x100 ? guest : nullptr; }
'''
POST = r'''
extern "C" uint64_t ppu_guest_call_ct(uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
/* Returns r13; the first word of the block becomes `mark` and must have been
 * `want`. arg 2: also nest a second callback, which must see the same r13. */
static int fails;
#define CHECK(c, m) do { bool ok = (c); printf("[%s] %s\n", ok ? "PASS" : "FAIL", m); fails += !ok; } while (0)
static void guest(ppu_context* c)
{
    uint8_t* tls = vm_base + (uint32_t)c->gpr[13] - 0x7000;
    if (tls[0] != (uint8_t)c->gpr[3]) c->gpr[13] = 0xBAD;
    tls[0] = (uint8_t)c->gpr[4];
    const uint64_t tp = c->gpr[13];
    if (c->gpr[5] && ppu_guest_call(0x100, c->gpr[4], c->gpr[4], 0, 0, 0, 0, 0, 0) != tp) { c->gpr[3] = 0; return; }
    c->gpr[3] = tp;
}
static uint64_t call(int want, int mark, int nest) { return ppu_guest_call(0x100, want, mark, nest, 0, 0, 0, 0, 0); }
int main()
{
    vm_base = (uint8_t*)calloc(1, ppu_vm_size);
    vm_base[g_tls_vaddr] = 7;                         /* the initial image */
    vm_base[PPU_TLS_IMG] = 1;                         /* the main thread's */
    ppu_context t{}; t.gpr[13] = 0x47000; vm_base[0x40000] = 5;
    g_active_ctx = &t;
    CHECK(call(5, 6, 1) == 0x47000, "a guest thread's callback has that thread's TLS, nested too");
    g_active_ctx = nullptr;
    uint64_t a = 0, a2 = 0, b = 0, c = 0;
    std::thread([&] { a = call(7, 9, 1); a2 = call(9, 9, 0);
                      std::thread([&] { b = call(7, 8, 0); }).join(); }).join();
    CHECK(a && a != 0xBAD && a != PPU_TLS_TP, "a host thread gets its own, filled with the image");
    CHECK(a2 == a, "and keeps it");
    CHECK(b && b != 0xBAD && b != a && b != PPU_TLS_TP, "two at once have two");
    bool same = true;
    for (int i = 0; i < 1000; i++) { std::thread([&] { c = call(7, 3, 0); }).join(); same &= c == a || c == b; }
    CHECK(same, "1000 later threads reuse them, filled anew");
    CHECK(vm_base[PPU_TLS_IMG] == 1, "the main thread's TLS is untouched");
    return fails != 0;
}
'''
src = (PRE + cut('static void ppu_tls_fill(', 'static void ppu_thread_entry_trampoline(')
       + cut('static std::mutex            s_cb_tls_mtx;', '/* Call a guest function by an already-resolved') + POST)
with tempfile.TemporaryDirectory(prefix='callback-tls-') as tmp:
    cpp, exe = Path(tmp) / 't.cpp', Path(tmp) / 't.exe'
    cpp.write_text(src)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-I' + str(root / 'include'),
                    '-I' + str(root / 'runtime/ppu'), str(cpp), '-o', str(exe)]
                   + ([] if os.name == 'nt' else ['-pthread']), check=True)
    raise SystemExit(subprocess.run([str(exe)], timeout=60).returncode)
