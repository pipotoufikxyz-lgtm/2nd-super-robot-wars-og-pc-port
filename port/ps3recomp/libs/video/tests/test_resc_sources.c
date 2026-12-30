/*
 * cellResc for a title that registers no display buffers of its own
 * (libs/video/cellResc.c): its RESC sources become the display buffers, and
 * cellRescSetConvertAndFlip(context, index) flips the one it names.
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_guest_mem[1u << 16];
uint8_t* vm_base = g_guest_mem;
uint32_t ppu_vm_size = 0;

#include "../cellResc.c"

static int g_pass, g_fail;
#define CHECK(cond) do { if (cond) g_pass++; else { g_fail++; \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

/* A recording cellGcm. */
static struct { u32 set, offset, pitch, width, height; } g_buf[8];
static u32   g_sets, g_flips, g_flip_id, g_flip_ctx;
static void (*g_flip_handler)(u32);
s32 cellGcmSetDisplayBuffer(u32 id, u32 offset, u32 pitch, u32 w, u32 h)
{
    g_buf[id].set = 1; g_buf[id].offset = offset; g_buf[id].pitch = pitch;
    g_buf[id].width = w; g_buf[id].height = h; g_sets++;
    return 0;
}
u32 cellGcm_display_buffer_count(void)
{
    u32 n = 0; for (int i = 0; i < 8; i++) n += g_buf[i].set; return n;
}
s32 _cellGcmSetFlipCommand(void* ctx, u32 id)
{
    g_flips++; g_flip_ctx = (u32)(uintptr_t)ctx; g_flip_id = id; return 0;
}
void cellGcmSetFlipHandler(void (*h)(u32))   { g_flip_handler = h; }
void cellGcmSetVBlankHandler(void (*h)(u32)) { (void)h; }

#define P(ea) ((void*)(uintptr_t)(ea))
#define CTX  0x0F900000u
#define CONF 0x1000u
#define SURF 0x1100u
#define SRC  0x1200u
#define MODE 0x1300u

/* A8R8G8B8, pitch 0x1600, 1280x720, as the title fills it. */
static void surface(u32 aa, u32 fmt, u32 offset)
{
    memset(g_guest_mem + SURF, 0, 0x40);
    vm_write8(SURF + 0, 1);  vm_write8(SURF + 1, (u8)aa); vm_write8(SURF + 2, (u8)fmt);
    vm_write32(SURF + 0x08, offset);
    vm_write32(SURF + 0x18, 0x1600);
    vm_write16(SURF + 0x34, 1280); vm_write16(SURF + 0x36, 720);
}

int main(void)
{
    static const u32 modes[][2] = { {1, 8}, {2, 4}, {4, 1}, {5, 2} };
    for (int i = 0; i < 4; i++) {
        CHECK(cellRescVideoOutResolutionId2RescBufferMode(modes[i][0], MODE) == 0);
        CHECK(vm_read32(MODE) == modes[i][1]);
    }
    CHECK(cellRescVideoOutResolutionId2RescBufferMode(3, MODE) < 0);

    surface(0, 8, 0x00200000);
    CHECK(cellRescGcmSurface2RescSrc(SURF, SRC) == 0);
    CHECK(vm_read32(SRC) == 0xA5 && vm_read32(SRC + 4) == 0x1600);
    CHECK(vm_read16(SRC + 8) == 1280 && vm_read16(SRC + 10) == 720);
    CHECK(vm_read32(SRC + 12) == 0x00200000);
    surface(3, 3, 0);
    cellRescGcmSurface2RescSrc(SURF, SRC);
    CHECK(vm_read32(SRC) == 0xA4 && vm_read16(SRC + 8) == 2560 && vm_read16(SRC + 10) == 720);
    surface(4, 8, 0);
    cellRescGcmSurface2RescSrc(SURF, SRC);
    CHECK(vm_read16(SRC + 8) == 2560 && vm_read16(SRC + 10) == 1440);

    CHECK(cellRescSetConvertAndFlip(P(CTX), 0) < 0);        /* not initialised */
    CHECK(cellRescInit(P(CONF)) == 0);
    cellRescSetFlipHandler((void (*)(u32))P(0x00D45AC8));
    CHECK((u32)(uintptr_t)g_flip_handler == 0x00D45AC8u);

    /* Two sources named again every frame, flipped in turn. */
    for (u32 f = 0; f < 6; f++) {
        const u32 i = f & 1;
        surface(0, 8, 0x00200000 + i * 0x400000);
        cellRescGcmSurface2RescSrc(SURF, SRC);
        CHECK(cellRescSetSrc((s32)i, P(SRC)) == 0);
        CHECK(cellRescSetConvertAndFlip(P(CTX), (s32)i) == 0);
        CHECK(g_flips == f + 1 && g_flip_id == i && g_flip_ctx == CTX);
    }
    CHECK(g_sets == 2);                                      /* registered once each */
    CHECK(g_buf[1].offset == 0x00600000 && g_buf[1].pitch == 0x1600);
    CHECK(g_buf[1].width == 1280 && g_buf[1].height == 720);
    CHECK(cellRescSetConvertAndFlip(P(CTX), 8) < 0);

    /* A title with display buffers of its own keeps them; the flips rotate. */
    cellRescExit();
    memset(g_buf, 0, sizeof g_buf);
    g_buf[0].set = g_buf[1].set = 1; g_buf[0].offset = 0x1000; g_sets = 0;
    CHECK(cellRescInit(P(CONF)) == 0);
    CHECK(cellRescSetSrc(0, P(SRC)) == 0);
    CHECK(g_sets == 0 && g_buf[0].offset == 0x1000);
    cellRescSetConvertAndFlip(P(CTX), 0); CHECK(g_flip_id == 0);
    cellRescSetConvertAndFlip(P(CTX), 0); CHECK(g_flip_id == 1);

    printf("resc sources: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
uint32_t g_ww_lo = 0xFFFFFFFFu, g_ww_hi = 0;
int      g_resv_store_active = 0;
void     ppu_resv_break_store(uint64_t ea) { (void)ea; }
void     spu_lockline_lock(void) {}
void     spu_lockline_unlock(void) {}
void     spu_coh_notify_write(uint32_t a) { (void)a; }
#include "ps3emu/guest_call.h"
ps3_guest_caller_fn g_ps3_guest_caller = 0;
