#!/usr/bin/env python3
"""sys_lwcond wait / signal / signal_all / signal_to (runtime/ppu/ppu_sysprx.cpp).

Builds the real lwmutex + lwcond section, pulled verbatim out of
ppu_sysprx.cpp, with real host threads over stubbed guest memory and checks:
  - an unsignalled wait stays asleep; a signal wakes exactly one, oldest first;
  - signal_all wakes every waiter of that lwcond and none of another;
  - signal_to wakes the named thread, and is CELL_EPERM if it is not waiting;
  - a timeout returns CELL_ETIMEDOUT, not early, with the lwmutex held again;
  - the recursion count survives, the wait needs ownership (CELL_EPERM);
  - a signaller that unlocks and relocks at once does not overtake the waiter;
  - signals racing with timeouts lose nothing (stress), destroy with waiters is
    CELL_EBUSY.
"""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include "win32_compat.h"
alignas(8) static uint8_t mem[0x10000];
static void vm_write32(uint32_t a, uint32_t v) { *(volatile uint32_t*)(mem + a) = __builtin_bswap32(v); }
static uint32_t vm_read32(uint32_t a) { return __builtin_bswap32(*(volatile uint32_t*)(mem + a)); }
struct ppu_context { uint64_t gpr[32]; uint64_t thread_id; };
extern "C" { volatile long long g_gcm_ref_pub_count; unsigned long long ppu_thread_cpu_us(unsigned) { return 0; }
             unsigned ppu_thread_prof_pc(unsigned) { return 0; } void ppu_thread_note_block(uint64_t) {} }
@@SECTION@@
static const uint32_t MTX = 0x1000, CV = 0x1100, CV2 = 0x1200;
static int fails = 0;
static void check(bool ok, const char* what) { printf("[%s] %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; }
typedef void (*fn)(ppu_context*);
static uint32_t call(fn f, uint32_t tid, uint64_t a, uint64_t b = 0)
{ ppu_context c = {}; c.thread_id = tid; c.gpr[3] = a; c.gpr[4] = b; f(&c); return (uint32_t)c.gpr[3]; }
static void ms(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }
static void lock(uint32_t t) { call(sys_lwmutex_lock, t, MTX); }
static void unlock(uint32_t t) { call(sys_lwmutex_unlock, t, MTX); }
static std::atomic<int> order_n; static uint32_t order[16];
static std::thread waiter(uint32_t tid, uint32_t cv)
{
    std::thread t([=] { lock(tid); uint32_t rc = call(sys_lwcond_wait, tid, cv);
        if (!rc && vm_read32(MTX + LWM_OWNER) == tid) order[order_n++] = tid;
        unlock(tid); });
    ms(60);
    return t;
}
int main()
{
    vm_write32(0x2000, 2); vm_write32(0x2004, 0x10);
    call(sys_lwmutex_create, 1, MTX, 0x2000);
    call(sys_lwcond_create, 1, CV, MTX); call(sys_lwcond_create, 1, CV2, MTX);

    check(call(sys_lwcond_signal, 1, CV) == 0, "signal without a waiter is CELL_OK");
    check(call(sys_lwcond_wait, 1, CV) == 0x80010009u, "wait without owning the lwmutex is CELL_EPERM");
    {
        std::thread a = waiter(2, CV), b = waiter(3, CV), c = waiter(4, CV2);
        check(order_n == 0, "waits stay asleep; an earlier signal is not remembered");
        check(call(sys_lwcond_destroy, 1, CV) == 0x8001000Au, "destroy with waiters is CELL_EBUSY");
        call(sys_lwcond_signal, 1, CV); ms(60);
        check(order_n == 1 && order[0] == 2, "signal wakes one thread, the oldest");
        check(call(sys_lwcond_signal_to, 1, CV, 9) == 0x80010009u, "signal_to a thread that does not wait is CELL_EPERM");
        check(call(sys_lwcond_signal_to, 1, CV, 4) == 0x80010009u, "signal_to a thread on another lwcond is CELL_EPERM");
        call(sys_lwcond_signal_all, 1, CV); ms(60);
        check(order_n == 2 && order[1] == 3, "signal_all leaves the other lwcond's waiter asleep");
        call(sys_lwcond_signal, 1, CV2);
        a.join(); b.join(); c.join();
        check(call(sys_lwcond_destroy, 1, CV2) == 0, "destroy without waiters is CELL_OK");
    }
    {
        order_n = 0;
        std::thread a = waiter(2, CV), b = waiter(3, CV), c = waiter(4, CV);
        check(call(sys_lwcond_signal_to, 1, CV, 3) == 0, "signal_to a waiting thread is CELL_OK"); ms(60);
        check(order_n == 1 && order[0] == 3, "signal_to wakes that thread");
        lock(1); call(sys_lwcond_signal_all, 1, CV); ms(60);
        check(order_n == 1, "signalled threads wait for the lwmutex");
        unlock(1); a.join(); b.join(); c.join();
        check(order_n == 3, "signal_all wakes all");
    }
    {
        lock(1); lock(1); lock(1);
        long long t0 = lwm_now_us();
        uint32_t rc = call(sys_lwcond_wait, 1, CV, 50000);
        long long dt = lwm_now_us() - t0;
        check(rc == 0x8001000Bu, "timeout is CELL_ETIMEDOUT");
        check(dt >= 50000 && dt < 500000, "timeout is in microseconds and not early");
        check(vm_read32(MTX + LWM_OWNER) == 1 && vm_read32(MTX + LWM_RECUR) == 3, "lwmutex and recursion count restored");
        check(call(sys_lwmutex_trylock, 2, MTX) == 0x8001000Au, "the lwmutex is really held");
        unlock(1); unlock(1); unlock(1);
    }
    {   /* The signaller relocks at once, many times. */
        order_n = 0; std::thread a = waiter(2, CV);
        lock(1); call(sys_lwcond_signal, 1, CV); unlock(1); lock(1);
        check(order_n == 1, "the waiter gets the lwmutex before the signaller's relock");
        unlock(1); a.join();
    }
    {   /* Tokens: every one produced must be consumed, waits race with timeouts. */
        static int tokens, eaten; static bool stop; const int N = 20000;
        std::vector<std::thread> ts;
        for (uint32_t t = 10; t < 14; t++) ts.emplace_back([=] {
            lock(t);
            for (;;) {
                while (!tokens && !stop) call(sys_lwcond_wait, t, CV, t & 1 ? 1000 : 0);
                if (!tokens) break;
                tokens--; eaten++;
            }
            unlock(t); });
        for (int i = 0; i < N; i++) { lock(1); tokens++; if (i & 1) call(sys_lwcond_signal, 1, CV); unlock(1);
                                      if (!(i & 1)) call(sys_lwcond_signal, 1, CV); }
        lock(1); stop = true; call(sys_lwcond_signal_all, 1, CV); unlock(1);
        for (auto& t : ts) t.join();
        check(eaten == N && !tokens && !s_lwc_head, "stress: every token consumed, no waiter left");
    }
    return fails ? 1 : 0;
}
'''


def main():
    cxx = os.environ.get('CXX') or shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if not cxx:
        print('SKIP: no C++ compiler')
        return
    src = (ROOT / 'runtime/ppu/ppu_sysprx.cpp').read_text(encoding='utf-8')
    a = src.index('#define LWM_OWNER')
    b = src.index('/* sys_ppu_thread_get_id(vm::ptr<u64> id)')
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / 't.cpp'
        exe = Path(tmp) / 't.exe'
        c.write_text(HARNESS.replace('@@SECTION@@', src[a:b]), encoding='utf-8')
        cmd = [cxx, '-std=c++17', '-O1', '-w', '-I', str(ROOT / 'runtime/platform'), str(c), '-o', str(exe)]
        if os.name != 'nt':
            cmd += ['-x', 'c', str(ROOT / 'runtime/platform/win32_compat.c'), '-lpthread']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(r.stderr[-3000:])
            raise SystemExit('FAIL: harness did not compile')
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end='')
        if r.returncode:
            raise SystemExit('FAIL: sys_lwcond semantics')
    print('PASS: sys_lwcond semantics')


if __name__ == '__main__':
    main()
