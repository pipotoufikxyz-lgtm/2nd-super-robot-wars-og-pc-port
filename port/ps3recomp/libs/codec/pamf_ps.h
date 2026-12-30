/*
 * ps3recomp - PAMF header and MPEG program stream reader
 *
 * No guest memory and no threads in here: cellPamf reads the header through
 * it, cellSail also feeds it the stream and gets access units back.
 */

#ifndef PS3RECOMP_PAMF_PS_H
#define PS3RECOMP_PAMF_PS_H

#include "ps3emu/ps3types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The header is all big-endian and unaligned. Offsets of what we use. */
#define PAMF_HDR_MAGIC        0x00   /* "PAMF" */
#define PAMF_HDR_VERSION      0x04   /* "0040" / "0041" */
#define PAMF_HDR_HEADER_SIZE  0x08   /* 2048-byte units */
#define PAMF_HDR_DATA_SIZE    0x0C   /* 2048-byte units */
#define PAMF_HDR_START_PTS    0x56   /* 48 bits, 90 kHz */
#define PAMF_HDR_END_PTS      0x5C
#define PAMF_HDR_MUX_RATE     0x62   /* 50 bytes/s units */
#define PAMF_HDR_NUM_STREAMS  0x87
#define PAMF_HDR_STREAMS      0x88   /* 48 bytes each */
#define PAMF_STREAM_SIZE      0x30

/* Stream header: coding type +0, stream id +4, private stream id +5, entry
 * point table offset +8 and count +0xC, codec parameters +0x10. */
#define PAMF_CODING_M2V       0x02
#define PAMF_CODING_AVC       0x1B
#define PAMF_CODING_LPCM      0x80
#define PAMF_CODING_AC3       0x81
#define PAMF_CODING_ATRAC3P   0xDC
#define PAMF_CODING_USER      0xDD

typedef struct PamfHeaderInfo {
    u32 header_size;      /* bytes; the program stream starts here */
    u64 data_size;        /* bytes */
    u64 start_pts, end_pts;
    u32 mux_rate;
    u32 num_streams;
} PamfHeaderInfo;

/* 0, or -1 (no PAMF), -2 (version), -3 (does not fit in `avail` bytes). */
int pamf_parse_header(const u8* h, u32 avail, PamfHeaderInfo* out);

/* ---- program stream -> access units ---- */

#define PAMF_NO_PTS  0xFFFFFFFFu     /* PTS are 32 bits in a PAMF */

enum { PAMF_AU_VIDEO = 0, PAMF_AU_AUDIO = 1 };
typedef void (*pamf_au_fn)(void* ctx, int kind, const u8* au, u32 size, u32 pts);

typedef struct PamfDemux PamfDemux;

/* video_coding 0 = no video; has_audio 0 = no audio. ATRAC3plus units are
 * handed out without their 8-byte 0FD0 header. */
PamfDemux* pamf_demux_open(u8 video_coding, u8 video_id,
                           int has_audio, u8 audio_sub_id,
                           pamf_au_fn fn, void* ctx);
void pamf_demux_push(PamfDemux* d, const u8* data, u32 size);
void pamf_demux_flush(PamfDemux* d);   /* end of stream: the last video unit */
void pamf_demux_reset(PamfDemux* d);
void pamf_demux_close(PamfDemux* d);

#ifdef __cplusplus
}
#endif
#endif
