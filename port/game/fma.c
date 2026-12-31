/* fma and fmaf with the processor's own instruction. The lifted PPU code calls
 * them for every fmadd. The static C library of Windows SDK 10.0.26100 as
 * downloaded by port/setup uses a software routine instead (10 ns against 3),
 * which cost the map 15 fps. A definition here is taken before the library's.
 * cpu_check.c makes sure the processor has the instruction. */
#include <immintrin.h>

__attribute__((target("fma"))) double fma(double x, double y, double z)
{
    return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(x), _mm_set_sd(y), _mm_set_sd(z)));
}

__attribute__((target("fma"))) float fmaf(float x, float y, float z)
{
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(x), _mm_set_ss(y), _mm_set_ss(z)));
}
