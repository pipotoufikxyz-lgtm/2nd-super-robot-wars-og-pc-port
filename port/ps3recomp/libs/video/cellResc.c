/*
 * ps3recomp - cellResc HLE implementation
 *
 * Resolution scaling stub. Since the recompiled game renders through
 * the host GPU, actual rescaling is handled by the host graphics API.
 * This module tracks state so game code that queries RESC works correctly.
 */

#include "cellResc.h"
#include "../../runtime/ppu/ppu_memory.h"   /* GUEST_PTR, vm_write*: translate + byte-swap */
#include "ps3emu/guest_call.h"   /* ps3_invoke_guest: handlers are guest OPDs */
#include <stdio.h>
#include <string.h>
#include "ps3emu/log_first.h"

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

static int s_initialized = 0;
static CellRescInitConfig s_config;
static u32 s_display_mode = CELL_RESC_1280x720;
static CellRescSrc s_src[8]; /* up to 8 color buffers */
static CellRescDsts s_dsts[4]; /* one per display mode */
/* Guest OPD addresses, not host function pointers: what a title passes is a
 * guest function descriptor, and calling it as a host pointer is a crash
 * waiting for the first title that sets one. Invoked through ps3_invoke_guest,
 * the same way cellGcmSetFlipHandler's is. */
static u32 s_flip_handler_opd = 0;
static u32 s_vblank_handler_opd = 0;
static u32 s_flip_target = 0;   /* display buffer the next convert-and-flip presents */
/* The title registered no display buffers of its own, so its RESC sources are
 * registered in their place (see resc_show_source). */
static int s_src_is_display = 0;
extern s32 cellGcmSetDisplayBuffer(u32 bufferId, u32 offset, u32 pitch, u32 width, u32 height);
extern s32 _cellGcmSetFlipCommand(void* ctx, u32 bufferId);
extern u32 cellGcm_display_buffer_count(void);
/* Their prototypes take host function pointer types; only the EA matters. */
extern void cellGcmSetFlipHandler(void (*handler)(u32));
extern void cellGcmSetVBlankHandler(void (*handler)(u32));
static s32 s_flip_status = 0;
static u64 s_last_flip_time = 0;
static float s_aspect_h = 1.0f;
static float s_aspect_v = 1.0f;
static float s_pal_ratio = 0.5f;

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellRescInit(const CellRescInitConfig* initConfig)
{
    printf("[cellResc] Init()\n");

    if (s_initialized)
        return (s32)CELL_RESC_ERROR_REINITIALIZED;

    if (!initConfig)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    s_config = *GUEST_PTR(initConfig, const CellRescInitConfig*);
    memset(s_src, 0, sizeof(s_src));
    memset(s_dsts, 0, sizeof(s_dsts));
    s_flip_handler_opd = 0;
    s_vblank_handler_opd = 0;
    s_flip_target = 0;
    s_src_is_display = 0;
    s_flip_status = 0;
    s_last_flip_time = 0;
    s_aspect_h = 1.0f;
    s_aspect_v = 1.0f;
    s_initialized = 1;
    return CELL_OK;
}

void cellRescExit(void)
{
    printf("[cellResc] Exit()\n");
    s_initialized = 0;
}

s32 cellRescSetDisplayMode(u32 displayMode)
{
    printf("[cellResc] SetDisplayMode(0x%x)\n", displayMode);

    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    s_display_mode = displayMode;
    return CELL_OK;
}

s32 cellRescGetNumColorBuffers(u32 displayMode, u32 palTemporalMode, u32* numBufs)
{
    (void)displayMode;

    if (!numBufs)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    /* PAL interpolation modes need extra buffers */
    switch (palTemporalMode) {
    case CELL_RESC_PAL_60_INTERPOLATE:
    case CELL_RESC_PAL_60_INTERPOLATE_30_DROP:
    case CELL_RESC_PAL_60_INTERPOLATE_DROP_FLEXIBLE:
        vm_write32((uint32_t)(uintptr_t)numBufs, 6);
        break;
    default:
        vm_write32((uint32_t)(uintptr_t)numBufs, 2);
        break;
    }
    return CELL_OK;
}

s32 cellRescGetBufferSize(u32* colorBufSize, u32* vertexBufSize, u32* fragmentBufSize)
{
    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    /* Provide reasonable buffer sizes for state tracking */
    if (colorBufSize)
        vm_write32((uint32_t)(uintptr_t)colorBufSize, 1920 * 1080 * 4); /* RGBA 1080p */
    if (vertexBufSize)
        vm_write32((uint32_t)(uintptr_t)vertexBufSize, 64 * 1024); /* 64KB vertex buffer */
    if (fragmentBufSize)
        vm_write32((uint32_t)(uintptr_t)fragmentBufSize, 256 * 1024); /* 256KB fragment shader */

    return CELL_OK;
}

s32 cellRescSetBufferAddress(void* colorBuf, void* vertexBuf, void* fragmentBuf)
{
    (void)colorBuf;
    (void)vertexBuf;
    (void)fragmentBuf;

    printf("[cellResc] SetBufferAddress()\n");

    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    /* In host-GPU mode we don't use these buffers directly */
    return CELL_OK;
}

/* cellRescVideoOutResolutionId2RescBufferMode(resolutionId, *bufferMode) */
s32 cellRescVideoOutResolutionId2RescBufferMode(u32 resolutionId, u32 mode_ea)
{
    u32 mode;
    switch (resolutionId) {                 /* CELL_VIDEO_OUT_RESOLUTION_* */
    case 1: mode = CELL_RESC_1920x1080; break;
    case 2: mode = CELL_RESC_1280x720;  break;
    case 4: mode = CELL_RESC_720x480;   break;
    case 5: mode = CELL_RESC_720x576;   break;
    default: return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;
    }
    if (!mode_ea) return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;
    vm_write32(mode_ea, mode);
    return CELL_OK;
}

/* Texture format that reads a surface color format (CELL_GCM_TEXTURE_*). */
static u8 resc_texture_format(u32 color_format, u32 surface_type)
{
    u8 f;
    switch (color_format) {
    case 1: case 2:          f = 0x82; break;    /* A1R5G5B5 */
    case 3:                  f = 0x84; break;    /* R5G6B5 */
    case 9:                  f = 0x81; break;    /* B8 */
    case 10:                 f = 0x8B; break;    /* G8B8 */
    case 11:                 f = 0x9A; break;    /* W16_Z16_Y16_X16_FLOAT */
    case 12:                 f = 0x9B; break;    /* W32_Z32_Y32_X32_FLOAT */
    case 13:                 f = 0x9C; break;    /* X32_FLOAT */
    default:                 f = 0x85; break;    /* the 32-bit ones: A8R8G8B8 */
    }
    return surface_type == 2 ? f : (u8)(f | 0x20);   /* 2 = swizzled, else LN */
}

/* cellRescGcmSurface2RescSrc(const CellGcmSurface*, CellRescSrc*): describe a
 * render target as a RESC source. A multisampled surface is described by its
 * samples, so it is wider (and with 4 samples higher) than its pixels. */
s32 cellRescGcmSurface2RescSrc(u32 surface_ea, u32 src_ea)
{
    if (!surface_ea || !src_ea) return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;
    const u32 type = vm_read8(surface_ea + 0x00);
    const u32 aa   = vm_read8(surface_ea + 0x01);
    const u32 fmt  = vm_read8(surface_ea + 0x02);
    const u32 xw   = aa >= 3 ? 2 : 1;            /* DIAGONAL_CENTERED_2 = 3 */
    const u32 xh   = aa >= 4 ? 2 : 1;            /* SQUARE_CENTERED_4 = 4, ROTATED = 5 */
    vm_write32(src_ea + 0,  resc_texture_format(fmt, type));
    vm_write32(src_ea + 4,  vm_read32(surface_ea + 0x18));                /* colorPitch[0] */
    vm_write16(src_ea + 8,  (u16)(vm_read16(surface_ea + 0x34) * xw));    /* width */
    vm_write16(src_ea + 10, (u16)(vm_read16(surface_ea + 0x36) * xh));    /* height */
    vm_write32(src_ea + 12, vm_read32(surface_ea + 0x08));                /* colorOffset[0] */
    return CELL_OK;
}

/* RESC owns the display buffers: a title that uses it never calls
 * cellGcmSetDisplayBuffer, it only names its render targets as sources. The
 * scale to the output size is the presenter's, so the source itself stands in
 * for the converted buffer: draws to it are display draws, and flipping it
 * shows it. A title that did register buffers of its own keeps them. */
static void resc_show_source(u32 index)
{
    if (!s_src_is_display && cellGcm_display_buffer_count()) return;
    s_src_is_display = 1;
    cellGcmSetDisplayBuffer(index, s_src[index].offset, s_src[index].pitch,
                            s_src[index].width, s_src[index].height);
}

s32 cellRescSetSrc(s32 index, const CellRescSrc* src)
{
    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    if (!src || index < 0 || index >= 8)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    /* Decoded to host order: the guest struct is big-endian. */
    const u32 ea = (u32)(uintptr_t)src;
    const CellRescSrc before = s_src[index];
    s_src[index].format = vm_read32(ea + 0);
    s_src[index].pitch  = vm_read32(ea + 4);
    s_src[index].width  = vm_read16(ea + 8);
    s_src[index].height = vm_read16(ea + 10);
    s_src[index].offset = vm_read32(ea + 12);
    /* Titles name their sources again every frame; only a change matters. */
    if (memcmp(&before, &s_src[index], sizeof before) != 0) {
        printf("[cellResc] SetSrc(%d): offset=0x%X pitch=%u %ux%u fmt=%u\n", index,
               s_src[index].offset, s_src[index].pitch, s_src[index].width,
               s_src[index].height, s_src[index].format);
        resc_show_source((u32)index);
    }
    return CELL_OK;
}

s32 cellRescSetDsts(u32 displayMode, const CellRescDsts* dsts)
{
    printf("[cellResc] SetDsts(mode=0x%x)\n", displayMode);

    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    if (!dsts)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    /* Map display mode to index */
    int idx = 0;
    if (displayMode & CELL_RESC_720x576) idx = 1;
    else if (displayMode & CELL_RESC_1280x720) idx = 2;
    else if (displayMode & CELL_RESC_1920x1080) idx = 3;

    s_dsts[idx] = *GUEST_PTR(dsts, const CellRescDsts*);
    return CELL_OK;
}

/* cellRescSetConvertAndFlip(CellGcmContextData* con, s32 index): queue the
 * conversion of source `index` and the flip that shows it.
 *
 * The context comes FIRST. Read as (index), the context pointer was taken for
 * the source and the flip went around the registered buffers blindly.
 *
 * The convert half is not emitted: the backend scales to the output itself
 * (PAL and interlace modes are not reproduced). The flip goes into the title's
 * command stream, after the draws it belongs to; its completion runs the flip
 * handler, as cellGcm does for any flip. */
/* On the console a source is only read by the conversion; it never becomes a
 * display buffer. Here the backend shows it directly, so it has to be one while
 * it is flipped, but not longer: SRW OG2 flips its scene surface (source 3)
 * during the short battle view, then renders into it off screen again. A source
 * is dropped once two others have each been flipped twice since its last flip;
 * that keeps double and triple buffering, and a lone source beside a pair. */
static u8 s_src_missed[8][8];   /* [source][other]: flips of `other` since `source` was shown */

static void resc_note_flip(u32 index)
{
    extern void cellGcm_forget_display_buffer(u32 id);
    extern int  cellGcm_display_buffer_registered(u32 id);
    if (!cellGcm_display_buffer_registered(index)) {
        resc_show_source(index);
        printf("[cellResc] source %u is shown again\n", index);
    }
    memset(s_src_missed[index], 0, sizeof s_src_missed[index]);
    for (u32 i = 0; i < 8; i++) {
        if (i == index || !cellGcm_display_buffer_registered(i)) continue;
        if (s_src_missed[i][index] < 2) s_src_missed[i][index]++;
        int others = 0;
        for (u32 k = 0; k < 8; k++) others += s_src_missed[i][k] >= 2;
        if (others >= 2) {
            cellGcm_forget_display_buffer(i);
            printf("[cellResc] source %u (offset 0x%X) is no longer shown\n", i, s_src[i].offset);
        }
    }
}

s32 cellRescSetConvertAndFlip(void* con, s32 index)
{
    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;
    if (!con || index < 0 || index >= 8)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    const u32 nbuf = cellGcm_display_buffer_count();
    s32 rc = -1;
    if (s_src_is_display) {
        resc_note_flip((u32)index);
        rc = _cellGcmSetFlipCommand(con, (u32)index);
    } else if (nbuf) {
        /* The title's own buffers: rotate, as RESC's double buffering does. */
        rc = _cellGcmSetFlipCommand(con, s_flip_target % nbuf);
        s_flip_target = (s_flip_target + 1) % nbuf;
    }
    s_flip_status = 0;      /* flip complete */
    s_last_flip_time++;

    { static int n = 0;
      if (PS3_LOG_FIRST(n, 4))
          printf("[cellResc] SetConvertAndFlip(ctx=0x%08X, src=%d) -> %s, %u display buffer(s)\n",
                 (u32)(uintptr_t)con, index, rc == CELL_OK ? "flip" : "NO FLIP", nbuf); }
    return CELL_OK;
}

/* cellRescSetWaitFlip(CellGcmContextData* con): makes the RSX, not the caller,
 * wait for the queued flip. The command stream here already holds at the flip
 * marker SetConvertAndFlip wrote. Blocking the PPU instead would wait for a
 * flip the title has not flushed yet. */
void cellRescSetWaitFlip(void* con)
{
    (void)con;
}

s32 cellRescSetFlipHandler(void (*handler)(u32))
{
    s_flip_handler_opd = (u32)(uintptr_t)handler;
    printf("[cellResc] SetFlipHandler(opd=0x%08X)\n", s_flip_handler_opd);
    cellGcmSetFlipHandler(handler);     /* runs when the flip completes */
    return CELL_OK;
}

s32 cellRescSetVBlankHandler(void (*handler)(u32))
{
    s_vblank_handler_opd = (u32)(uintptr_t)handler;
    printf("[cellResc] SetVBlankHandler(opd=0x%08X)\n", s_vblank_handler_opd);
    cellGcmSetVBlankHandler(handler);
    return CELL_OK;
}

s32 cellRescGetDisplayMode(u32* displayMode)
{
    if (!displayMode)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    vm_write32((uint32_t)(uintptr_t)displayMode, s_display_mode);
    return CELL_OK;
}

s32 cellRescGetLastFlipTime(u64* time)
{
    if (!time)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    vm_write64((uint32_t)(uintptr_t)time, s_last_flip_time);
    return CELL_OK;
}

void cellRescResetFlipStatus(void)
{
    s_flip_status = 1; /* waiting for next flip */
}

s32 cellRescGetFlipStatus(void)
{
    /* Auto-complete pending flips when polled, so games don't stall
     * waiting for events in the null renderer. */
    if (s_flip_status == 1) {
        s_flip_status = 0;
        s_last_flip_time++;
        if (s_flip_handler_opd)
            ps3_invoke_guest(s_flip_handler_opd, 1, 0, 0, 0, 0, 0, 0, 0);
        if (s_vblank_handler_opd)
            ps3_invoke_guest(s_vblank_handler_opd, 1, 0, 0, 0, 0, 0, 0, 0);
    }
    return s_flip_status;
}

s32 cellRescSetPalInterpolateDropFlexRatio(float ratio)
{
    printf("[cellResc] SetPalInterpolateDropFlexRatio(%.2f)\n", ratio);
    s_pal_ratio = ratio;
    return CELL_OK;
}

s32 cellRescCreateInterlaceTable(void* buf, float ea, u32 tableLen, s32 depth)
{
    (void)ea;
    (void)depth;

    printf("[cellResc] CreateInterlaceTable(len=%u, depth=%d)\n", tableLen, depth);

    if (!buf)
        return (s32)CELL_RESC_ERROR_BAD_ARGUMENT;

    /* Fill with simple linear interpolation weights */
    float* table = (float*)buf;
    for (u32 i = 0; i < tableLen; i++)
        table[i] = (float)i / (float)(tableLen > 1 ? tableLen - 1 : 1);

    return CELL_OK;
}

s32 cellRescAdjustAspectRatio(float horizontal, float vertical)
{
    printf("[cellResc] AdjustAspectRatio(h=%.2f, v=%.2f)\n", horizontal, vertical);

    if (!s_initialized)
        return (s32)CELL_RESC_ERROR_NOT_INITIALIZED;

    s_aspect_h = horizontal;
    s_aspect_v = vertical;
    return CELL_OK;
}
