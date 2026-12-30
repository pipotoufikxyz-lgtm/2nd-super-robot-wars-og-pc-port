/*
 * ps3recomp - cellPamf HLE implementation
 *
 * A reader points at a PAMF header the title keeps in guest memory. Its state
 * is held on this side, keyed by the guest address of the reader, so nothing
 * is assumed about the 0x80 bytes the title set aside.
 */

#include "cellPamf.h"
#include "pamf_ps.h"
#include "../../runtime/ppu/ppu_memory.h"
#include <stdio.h>
#include <string.h>

#define PEA(p) ((u32)(uintptr_t)(p))

#define PAMF_MAX_READERS 16

typedef struct {
    u32 ea;            /* 0 = free */
    u32 hdr;           /* guest address of the header */
    u32 stream;        /* selected stream */
    u32 used;          /* for reuse of the oldest */
    PamfHeaderInfo h;
} PamfReaderState;

static PamfReaderState s_readers[PAMF_MAX_READERS];
static u32 s_use;

static PamfReaderState* pamf_get(CellPamfReader* reader)
{
    if (!reader) return NULL;
    for (int i = 0; i < PAMF_MAX_READERS; i++)
        if (s_readers[i].ea == PEA(reader)) {
            s_readers[i].used = ++s_use;
            return &s_readers[i];
        }
    return NULL;
}

static s32 pamf_parse(u32 hdr, u64 file_size, PamfHeaderInfo* h)
{
    if (!hdr) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    /* The stream table is inside the first 2048-byte unit for up to 39
     * streams, and a title may have read no more than that. */
    const u32 avail = file_size && file_size < 2048 ? (u32)file_size : 2048;
    switch (pamf_parse_header(vm_base + hdr, avail, h)) {
    case 0:  return CELL_OK;
    case -2: return (s32)CELL_PAMF_ERROR_UNSUPPORTED_VERSION;
    default: return (s32)CELL_PAMF_ERROR_INVALID_PAMF;
    }
}

static const u8* pamf_stream(const PamfReaderState* r, u32 i)
{
    return vm_base + r->hdr + PAMF_HDR_STREAMS + i * PAMF_STREAM_SIZE;
}

static u16 pamf_be16(const u8* p) { return (u16)(p[0] << 8 | p[1]); }
static u32 pamf_be32(const u8* p) { return (u32)pamf_be16(p) << 16 | pamf_be16(p + 2); }

/* Stream type, and the channel in *ch; -1 for a coding type we do not know. */
static s32 type_channel(const u8* s, u32* ch)
{
    *ch = s[4] & 0x0F;
    if (s[0] == PAMF_CODING_AVC) return CELL_PAMF_STREAM_TYPE_AVC;
    if (s[0] == PAMF_CODING_M2V) return CELL_PAMF_STREAM_TYPE_M2V;
    *ch = s[5] & 0x0F;
    switch (s[0]) {
    case PAMF_CODING_ATRAC3P: return CELL_PAMF_STREAM_TYPE_ATRAC3PLUS;
    case PAMF_CODING_LPCM:    return CELL_PAMF_STREAM_TYPE_PAMF_LPCM;
    case PAMF_CODING_AC3:     return CELL_PAMF_STREAM_TYPE_AC3;
    case PAMF_CODING_USER:    return CELL_PAMF_STREAM_TYPE_USER_DATA;
    }
    return -1;
}

static int type_matches(s32 type, u8 want)
{
    if (want == CELL_PAMF_STREAM_TYPE_VIDEO)
        return type == CELL_PAMF_STREAM_TYPE_AVC || type == CELL_PAMF_STREAM_TYPE_M2V;
    if (want == CELL_PAMF_STREAM_TYPE_AUDIO)
        return type >= CELL_PAMF_STREAM_TYPE_ATRAC3PLUS && type <= CELL_PAMF_STREAM_TYPE_AC3;
    return type == want;
}

/* Whole-file queries */

s32 cellPamfVerify(const void* pamfAddr, u64 fileSize)
{
    PamfHeaderInfo h;
    const s32 rc = pamf_parse(PEA(pamfAddr), fileSize, &h);
    if (rc) return rc;
    if (fileSize && h.header_size + h.data_size > fileSize)
        return (s32)CELL_PAMF_ERROR_INVALID_PAMF;
    return CELL_OK;
}

s32 cellPamfGetHeaderSize2(const void* pamfAddr, u64 fileSize, u32 attribute, u64* size)
{
    (void)attribute;
    PamfHeaderInfo h;
    const s32 rc = pamf_parse(PEA(pamfAddr), fileSize, &h);
    if (!rc && size) vm_write64(PEA(size), h.header_size);
    return rc;
}

s32 cellPamfGetHeaderSize(const void* pamfAddr, u64 fileSize, u64* size)
{
    return cellPamfGetHeaderSize2(pamfAddr, fileSize, 0, size);
}

s32 cellPamfGetStreamOffsetAndSize(const void* pamfAddr, u64 fileSize, u64* offset, u64* size)
{
    PamfHeaderInfo h;
    const s32 rc = pamf_parse(PEA(pamfAddr), fileSize, &h);
    if (rc) return rc;
    if (offset) vm_write64(PEA(offset), h.header_size);
    if (size) vm_write64(PEA(size), h.data_size);
    return CELL_OK;
}

/* Reader */

s32 cellPamfReaderInitialize(CellPamfReader* reader, const void* pamfAddr,
                             u64 fileSize, u32 attribute)
{
    (void)attribute;
    if (!reader) return (s32)CELL_PAMF_ERROR_INVALID_ARG;

    PamfHeaderInfo h;
    const s32 rc = pamf_parse(PEA(pamfAddr), fileSize, &h);
    PamfReaderState* r = pamf_get(reader);
    if (rc) {
        if (r) r->ea = 0;
        printf("[cellPamf] ReaderInitialize(0x%08X): 0x%08X\n", PEA(reader), (u32)rc);
        return rc;
    }
    if (!r) {
        r = &s_readers[0];
        for (int i = 0; i < PAMF_MAX_READERS && r->ea; i++)
            if (!s_readers[i].ea || s_readers[i].used < r->used)
                r = &s_readers[i];
    }
    r->ea = PEA(reader);
    r->hdr = PEA(pamfAddr);
    r->stream = 0;
    r->used = ++s_use;
    r->h = h;
    printf("[cellPamf] ReaderInitialize(0x%08X): %u streams, %llu ms\n", PEA(reader),
           h.num_streams, (unsigned long long)((h.end_pts - h.start_pts) / 90));
    return CELL_OK;
}

#define READER_OR_FAIL() \
    PamfReaderState* r = pamf_get(reader); \
    if (!r) return (s32)CELL_PAMF_ERROR_INVALID_ARG

/* CellCodecTimeStamp is {be32 upper, be32 lower}: one big-endian u64. */
s32 cellPamfReaderGetPresentationStartTime(CellPamfReader* reader, u64* startTime)
{
    READER_OR_FAIL();
    if (!startTime) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    vm_write64(PEA(startTime), r->h.start_pts);
    return CELL_OK;
}

s32 cellPamfReaderGetPresentationEndTime(CellPamfReader* reader, u64* endTime)
{
    READER_OR_FAIL();
    if (!endTime) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    vm_write64(PEA(endTime), r->h.end_pts);
    return CELL_OK;
}

u32 cellPamfReaderGetMuxRateBound(CellPamfReader* reader)
{
    const PamfReaderState* r = pamf_get(reader);
    return r ? r->h.mux_rate : 0;
}

s32 cellPamfReaderGetNumberOfStreams(CellPamfReader* reader)
{
    READER_OR_FAIL();
    return (s32)r->h.num_streams;
}

s32 cellPamfReaderGetNumberOfSpecificStreams(CellPamfReader* reader, u8 streamType)
{
    READER_OR_FAIL();
    s32 n = 0;
    u32 ch;
    for (u32 i = 0; i < r->h.num_streams; i++)
        n += type_matches(type_channel(pamf_stream(r, i), &ch), streamType);
    return n;
}

s32 cellPamfReaderSetStreamWithIndex(CellPamfReader* reader, u8 streamIndex)
{
    READER_OR_FAIL();
    if (streamIndex >= r->h.num_streams) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    r->stream = streamIndex;
    return CELL_OK;
}

/* These two return the index of the stream they selected. */
s32 cellPamfReaderSetStreamWithTypeAndIndex(CellPamfReader* reader, u8 streamType, u8 index)
{
    READER_OR_FAIL();
    u32 ch, n = 0;
    for (u32 i = 0; i < r->h.num_streams; i++)
        if (type_matches(type_channel(pamf_stream(r, i), &ch), streamType) && n++ == index) {
            r->stream = i;
            return (s32)i;
        }
    return (s32)CELL_PAMF_ERROR_STREAM_NOT_FOUND;
}

s32 cellPamfReaderSetStreamWithTypeAndChannel(CellPamfReader* reader, u8 streamType, u8 channel)
{
    READER_OR_FAIL();
    u32 ch;
    for (u32 i = 0; i < r->h.num_streams; i++)
        if (type_matches(type_channel(pamf_stream(r, i), &ch), streamType) && ch == channel) {
            r->stream = i;
            return (s32)i;
        }
    return (s32)CELL_PAMF_ERROR_STREAM_NOT_FOUND;
}

s32 cellPamfReaderGetStreamIndex(CellPamfReader* reader)
{
    READER_OR_FAIL();
    return (s32)r->stream;
}

s32 cellPamfReaderGetStreamTypeAndChannel(CellPamfReader* reader, u8* type, u8* channel)
{
    READER_OR_FAIL();
    if (r->stream >= r->h.num_streams) return (s32)CELL_PAMF_ERROR_INVALID_PAMF;
    u32 ch;
    const s32 t = type_channel(pamf_stream(r, r->stream), &ch);
    if (t < 0) return (s32)CELL_PAMF_ERROR_UNKNOWN_STREAM;
    if (type) vm_write8(PEA(type), (u8)t);
    if (channel) vm_write8(PEA(channel), (u8)ch);
    return CELL_OK;
}

/* CellCodecEsFilterId: major, minor, supplemental 1 and 2, u32 each. */
s32 cellPamfStreamTypeToEsFilterId(u8 streamType, u8 channel, void* esFilterId)
{
    if (!esFilterId || channel > 15) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    u32 major = 0xBD, minor = channel;
    switch (streamType) {
    case CELL_PAMF_STREAM_TYPE_AVC:
    case CELL_PAMF_STREAM_TYPE_M2V:        major = 0xE0u | channel; minor = 0; break;
    case CELL_PAMF_STREAM_TYPE_ATRAC3PLUS: break;
    case CELL_PAMF_STREAM_TYPE_PAMF_LPCM:  minor |= 0x40; break;
    case CELL_PAMF_STREAM_TYPE_AC3:        minor |= 0x30; break;
    case CELL_PAMF_STREAM_TYPE_USER_DATA:  minor |= 0x20; break;
    default: return (s32)CELL_PAMF_ERROR_UNKNOWN_TYPE;
    }
    const u32 out = PEA(esFilterId);
    vm_write32(out, major);
    vm_write32(out + 4, minor);
    vm_write32(out + 8, 0);
    vm_write32(out + 12, 0);
    return CELL_OK;
}

s32 cellPamfReaderGetEsFilterId(CellPamfReader* reader, void* esFilterId)
{
    READER_OR_FAIL();
    if (r->stream >= r->h.num_streams) return (s32)CELL_PAMF_ERROR_INVALID_PAMF;
    u32 ch;
    const s32 t = type_channel(pamf_stream(r, r->stream), &ch);
    if (t < 0) return (s32)CELL_PAMF_ERROR_UNKNOWN_STREAM;
    return cellPamfStreamTypeToEsFilterId((u8)t, (u8)ch, esFilterId);
}

/* The colour description both video types end with; zero when the stream has
 * none. in = the parameter block, out = the videoFormat field. */
static void put_colour(u32 out, const u8* in, int present)
{
    vm_write8(out + 0, present ? in[0x14] >> 5 : 0);
    vm_write8(out + 1, present ? in[0x14] >> 4 & 1 : 0);
    vm_write8(out + 2, present ? in[0x15] : 0);
    vm_write8(out + 3, present ? in[0x16] : 0);
    vm_write8(out + 4, present ? in[0x17] : 0);
}

s32 cellPamfReaderGetStreamInfo(CellPamfReader* reader, void* info, u32 infoSize)
{
    READER_OR_FAIL();
    if (!info) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    if (r->stream >= r->h.num_streams) return (s32)CELL_PAMF_ERROR_INVALID_PAMF;

    const u8* s = pamf_stream(r, r->stream);
    const u8* p = s + 0x10;
    const u32 out = PEA(info);
    const int sar = p[3] == 0xFF;       /* aspect ratio code 255: given in full */
    u32 ch;
    switch (type_channel(s, &ch)) {
    case CELL_PAMF_STREAM_TYPE_AVC:
        if (infoSize < 0x20) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
        vm_write8(out + 0x00, p[0]);
        vm_write8(out + 0x01, p[1]);
        vm_write8(out + 0x02, p[2] >> 7);
        vm_write8(out + 0x03, p[2] >> 6 & 1);
        vm_write8(out + 0x04, (u8)((p[2] & 0x0F) - 1));
        vm_write8(out + 0x05, p[3]);
        vm_write16(out + 0x06, sar ? pamf_be16(p + 4) : 0);
        vm_write16(out + 0x08, sar ? pamf_be16(p + 6) : 0);
        vm_write16(out + 0x0A, (u16)(p[9] * 16));
        vm_write16(out + 0x0C, (u16)(p[11] * 16));
        for (u32 i = 0; i < 4; i++)     /* crop left, right, top, bottom */
            vm_write16(out + 0x0E + i * 2, pamf_be16(p + 0x0C + i * 2));
        put_colour(out + 0x16, p, p[2] >> 6 & 1);
        vm_write8(out + 0x1B, p[0x18] >> 7);
        vm_write8(out + 0x1C, p[0x18] >> 6 & 1);
        vm_write8(out + 0x1D, p[0x18] >> 4 & 3);
        vm_write8(out + 0x1E, p[0x18] & 3);
        vm_write8(out + 0x1F, p[0x19]);
        return CELL_OK;

    case CELL_PAMF_STREAM_TYPE_M2V:
        if (infoSize < 0x18) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
        vm_write8(out + 0x00, p[0] == 0x44 ? 3 : p[0] == 0x48 ? 1 : 0xFF);
        vm_write8(out + 0x01, p[2] >> 7);
        vm_write8(out + 0x02, p[2] >> 6 & 1);
        vm_write8(out + 0x03, p[2] & 0x0F);
        vm_write8(out + 0x04, p[3]);
        vm_write16(out + 0x06, sar ? pamf_be16(p + 4) : 0);
        vm_write16(out + 0x08, sar ? pamf_be16(p + 6) : 0);
        vm_write16(out + 0x0A, (u16)(p[9] * 16));
        vm_write16(out + 0x0C, (u16)(p[11] * 16));
        vm_write16(out + 0x0E, pamf_be16(p + 0x0C));
        vm_write16(out + 0x10, pamf_be16(p + 0x0E));
        put_colour(out + 0x12, p, p[2] >> 6 & 1);
        return CELL_OK;

    case CELL_PAMF_STREAM_TYPE_ATRAC3PLUS:
    case CELL_PAMF_STREAM_TYPE_AC3:
    case CELL_PAMF_STREAM_TYPE_PAMF_LPCM:
        if (infoSize < 8) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
        vm_write32(out, p[3] & 0x0F);   /* 1 = 48 kHz */
        vm_write8(out + 4, p[2] & 0x0F);
        if (s[0] == PAMF_CODING_LPCM)
            vm_write16(out + 6, p[4] == 0x40 ? 16 : 24);
        return CELL_OK;

    case CELL_PAMF_STREAM_TYPE_USER_DATA:
        return (s32)CELL_PAMF_ERROR_NOT_AVAILABLE;
    }
    return (s32)CELL_PAMF_ERROR_INVALID_PAMF;
}

/* Entry points: 12 bytes each in the file. */

u32 cellPamfReaderGetNumberOfEp(CellPamfReader* reader)
{
    const PamfReaderState* r = pamf_get(reader);
    if (!r || r->stream >= r->h.num_streams) return 0;
    return pamf_be32(pamf_stream(r, r->stream) + 0x0C);
}

s32 cellPamfReaderGetEpWithIndex(CellPamfReader* reader, u32 epIndex, CellPamfEp* ep)
{
    READER_OR_FAIL();
    if (!ep) return (s32)CELL_PAMF_ERROR_INVALID_ARG;
    if (epIndex >= cellPamfReaderGetNumberOfEp(reader)) return (s32)CELL_PAMF_ERROR_EP_NOT_FOUND;
    const u8* e = vm_base + r->hdr + pamf_be32(pamf_stream(r, r->stream) + 8) + epIndex * 12;
    const u32 out = PEA(ep);
    vm_write32(out + 0x00, (pamf_be16(e) >> 14) + 1u);
    vm_write32(out + 0x04, (pamf_be16(e) & 0x1FFFu) * 2048u);
    vm_write32(out + 0x08, pamf_be16(e + 2));
    vm_write32(out + 0x0C, pamf_be32(e + 4));
    vm_write64(out + 0x10, (u64)pamf_be32(e + 8) * 2048);
    return CELL_OK;
}
