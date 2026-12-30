/*
 * test_pamf_uninit_reader - cellPamf calls on a reader that was never
 * successfully initialised.
 *
 * A title can ask a PAMF reader for its presentation start time before
 * cellPamfReaderInitialize has run on it, for example when its movie never
 * opened. The reader table handed such an EA a fresh, zeroed slot, and the
 * getter then read the header through its NULL pamfAddr (an access violation
 * at NULL+0x18 for GetPresentationStartTime). Every call except Initialize
 * now looks the reader up instead, and an unknown or failed reader is
 * CELL_PAMF_ERROR_INVALID_ARG.
 *
 * Checks, all through guest EAs:
 *   - each reader call on an EA Initialize never saw fails cleanly and
 *     leaves its output untouched;
 *   - a reader whose Initialize failed (bad magic) stays invalid;
 *   - a reader initialised from a well-formed header still answers.
 *
 *   cc -std=gnu17 -I include -o test_pamf_uninit_reader libs/codec/tests/test_pamf_uninit_reader.c libs/codec/pamf_ps.c
 * Driven by tools/test_pamf_uninit_reader.py.
 */
#include "../cellPamf.c"
#include <stdlib.h>

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

static int fails = 0;
#define CHECK(c, ...) do { printf((c) ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); printf("\n"); \
                           fflush(stdout); if (!(c)) fails++; } while (0)

#define INVALID ((s32)CELL_PAMF_ERROR_INVALID_ARG)
#define EA(x)   ((CellPamfReader*)(uintptr_t)(x))
#define OUT(x)  ((void*)(uintptr_t)(x))

static const u32 READER_NEW  = 0x1000;   /* never initialised */
static const u32 READER_BAD  = 0x1080;   /* Initialize failed */
static const u32 READER_GOOD = 0x1100;   /* initialised */
static const u32 OUT_EA      = 0x2000;   /* output scratch */
static const u32 HDR_EA      = 0x10000;  /* PAMF header */
static const u32 BAD_EA      = 0x20000;  /* header with the wrong magic */

static void put32(u32 ea, u32 v) { vm_write32(ea, v); }

/* One AVC stream (1280x720) with one entry point, in the file layout. */
static void build_header(void)
{
    u8* h = vm_base + HDR_EA;
    memcpy(h, "PAMF0041", 8);
    put32(HDR_EA + PAMF_HDR_HEADER_SIZE, 1);
    put32(HDR_EA + PAMF_HDR_DATA_SIZE, 1);
    put32(HDR_EA + PAMF_HDR_START_PTS + 2, 0x1234);
    put32(HDR_EA + PAMF_HDR_END_PTS + 2, 0x5678);
    put32(HDR_EA + PAMF_HDR_MUX_RATE, 0x9ABC);
    h[PAMF_HDR_NUM_STREAMS] = 1;
    u8* s = h + PAMF_HDR_STREAMS;
    s[0] = PAMF_CODING_AVC;
    s[4] = 0xE0;
    put32(HDR_EA + PAMF_HDR_STREAMS + 8, 0x200);    /* entry point table */
    put32(HDR_EA + PAMF_HDR_STREAMS + 0xC, 1);
    s[0x19] = 1280 / 16;
    s[0x1B] = 720 / 16;
    memcpy(vm_base + BAD_EA, h, 0x800);
    put32(BAD_EA + PAMF_HDR_MAGIC, 0x4E4F5045);  /* "NOPE" */
}

static void poison_out(void) { memset(vm_base + OUT_EA, 0xAA, 0x100); }
static int out_untouched(void)
{
    for (int i = 0; i < 0x100; i++)
        if (vm_base[OUT_EA + i] != 0xAA) return 0;
    return 1;
}

static void expect_invalid(u32 reader, const char* what)
{
    s32 r;
    poison_out();
    r = cellPamfReaderGetPresentationStartTime(EA(reader), OUT(OUT_EA));
    CHECK(r == INVALID && out_untouched(), "%s: GetPresentationStartTime -> 0x%08X", what, (u32)r);
    poison_out();
    r = cellPamfReaderGetPresentationEndTime(EA(reader), OUT(OUT_EA));
    CHECK(r == INVALID && out_untouched(), "%s: GetPresentationEndTime -> 0x%08X", what, (u32)r);
    u32 mux = cellPamfReaderGetMuxRateBound(EA(reader));
    CHECK(mux == 0, "%s: GetMuxRateBound -> %u", what, mux);
    r = cellPamfReaderGetNumberOfStreams(EA(reader));
    CHECK(r == INVALID, "%s: GetNumberOfStreams -> 0x%08X", what, (u32)r);
    r = cellPamfReaderGetNumberOfSpecificStreams(EA(reader), CELL_PAMF_STREAM_TYPE_AVC);
    CHECK(r == INVALID, "%s: GetNumberOfSpecificStreams -> 0x%08X", what, (u32)r);
    r = cellPamfReaderSetStreamWithTypeAndIndex(EA(reader), CELL_PAMF_STREAM_TYPE_AVC, 0);
    CHECK(r == INVALID, "%s: SetStreamWithTypeAndIndex -> 0x%08X", what, (u32)r);
    r = cellPamfReaderSetStreamWithTypeAndChannel(EA(reader), CELL_PAMF_STREAM_TYPE_AVC, 0);
    CHECK(r == INVALID, "%s: SetStreamWithTypeAndChannel -> 0x%08X", what, (u32)r);
    r = cellPamfReaderSetStreamWithIndex(EA(reader), 0);
    CHECK(r == INVALID, "%s: SetStreamWithIndex -> 0x%08X", what, (u32)r);
    r = cellPamfReaderGetStreamIndex(EA(reader));
    CHECK(r == INVALID, "%s: GetStreamIndex -> 0x%08X", what, (u32)r);
    poison_out();
    r = cellPamfReaderGetStreamInfo(EA(reader), OUT(OUT_EA), 0x40);
    CHECK(r == INVALID && out_untouched(), "%s: GetStreamInfo -> 0x%08X", what, (u32)r);
    u32 eps = cellPamfReaderGetNumberOfEp(EA(reader));
    CHECK(eps == 0 || eps == (u32)INVALID, "%s: GetNumberOfEp -> 0x%08X", what, eps);
    poison_out();
    r = cellPamfReaderGetEpWithIndex(EA(reader), 0, OUT(OUT_EA));
    CHECK(r == INVALID && out_untouched(), "%s: GetEp -> 0x%08X", what, (u32)r);
}

int main(void)
{
    ppu_vm_size = 0x40000;
    vm_base = calloc(1, ppu_vm_size);
    if (!vm_base) return 2;
    build_header();

    /* Before any Initialize at all. */
    expect_invalid(READER_NEW, "never initialised");

    /* A failed Initialize leaves that reader invalid. */
    s32 r = cellPamfReaderInitialize(EA(READER_BAD), OUT(BAD_EA), 0x800, 0);
    CHECK(r == (s32)CELL_PAMF_ERROR_INVALID_PAMF, "bad magic: Initialize -> 0x%08X", (u32)r);
    expect_invalid(READER_BAD, "failed Initialize");

    /* A good reader still works, and the others stay invalid beside it. */
    r = cellPamfReaderInitialize(EA(READER_GOOD), OUT(HDR_EA), 0x800, 0);
    CHECK(r == CELL_OK, "good header: Initialize -> 0x%08X", (u32)r);
    r = cellPamfReaderGetPresentationStartTime(EA(READER_GOOD), OUT(OUT_EA));
    CHECK(r == CELL_OK && vm_read64(OUT_EA) == 0x1234, "initialised: start time 0x%llX",
          (unsigned long long)vm_read64(OUT_EA));
    r = cellPamfReaderGetPresentationEndTime(EA(READER_GOOD), OUT(OUT_EA));
    CHECK(r == CELL_OK && vm_read64(OUT_EA) == 0x5678, "initialised: end time 0x%llX",
          (unsigned long long)vm_read64(OUT_EA));
    CHECK(cellPamfReaderGetMuxRateBound(EA(READER_GOOD)) == 0x9ABC, "initialised: mux rate");
    CHECK(cellPamfReaderGetNumberOfStreams(EA(READER_GOOD)) == 1, "initialised: one stream");
    CHECK(cellPamfReaderGetNumberOfEp(EA(READER_GOOD)) == 1, "initialised: one entry point");
    r = cellPamfReaderGetEpWithIndex(EA(READER_GOOD), 0, OUT(OUT_EA));
    CHECK(r == CELL_OK, "initialised: entry point 0 -> 0x%08X", (u32)r);
    r = cellPamfReaderGetEpWithIndex(EA(READER_GOOD), 1, OUT(OUT_EA));
    CHECK(r == (s32)CELL_PAMF_ERROR_EP_NOT_FOUND, "initialised: no entry point 1 -> 0x%08X", (u32)r);
    r = cellPamfReaderGetStreamInfo(EA(READER_GOOD), OUT(OUT_EA), 0x20);
    CHECK(r == CELL_OK && vm_read16(OUT_EA + 0xA) == 1280 && vm_read16(OUT_EA + 0xC) == 720,
          "initialised: %ux%u", vm_read16(OUT_EA + 0xA), vm_read16(OUT_EA + 0xC));
    r = cellPamfReaderGetStreamInfo(EA(READER_GOOD), OUT(OUT_EA), 0x18);
    CHECK(r == INVALID, "initialised: too small an info -> 0x%08X", (u32)r);
    expect_invalid(READER_NEW, "never initialised, beside a good reader");

    printf(fails ? "FAIL: %d check(s)\n" : "PASS: cellPamf reader calls on uninitialised readers\n", fails);
    return fails ? 1 : 0;
}
