/* The sound mixer and the ATRAC3 decoder are compiled for AVX2 (CMakeLists.txt), fma.c for FMA.
 * Say so on a CPU without it instead of dying on an illegal instruction. This
 * file is compiled without AVX2, and the early constructor priority puts it
 * before the generated code that registers itself. CPU_CHECK_FAIL=1 tests it. */
#include <immintrin.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>

__attribute__((target("xsave"))) static int ymm_enabled(void) { return (_xgetbv(0) & 6) == 6; }

static int has_avx2_fma(void)
{
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    if (!(r[2] & (1 << 12)) || !(r[2] & (1 << 27)) || !(r[2] & (1 << 28)) || !ymm_enabled()) return 0;
    __cpuidex(r, 7, 0);
    return (r[1] >> 5) & 1;
}

__attribute__((constructor(101))) static void cpu_check(void)
{
    if (has_avx2_fma() && !getenv("CPU_CHECK_FAIL")) return;
    fprintf(stderr, "This program needs a processor with AVX2 and FMA (Intel Haswell 2013, AMD Excavator 2015 or newer).\n");
    fflush(stderr);
    _exit(3);
}
