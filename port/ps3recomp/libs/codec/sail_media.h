/*
 * ps3recomp - cellSail's playback engine
 *
 * One SailMedia plays one PAMF at a time: a worker thread reads the file,
 * splits it, decodes H.264 / MPEG-2 and ATRAC3plus, and keeps a short queue of
 * pictures and PCM. cellSail pulls from the queues. Nothing in here knows about
 * guest memory: files come through SailMediaIo, which may call the title's own
 * file functions, and always runs on the worker thread.
 */

#ifndef PS3RECOMP_SAIL_MEDIA_H
#define PS3RECOMP_SAIL_MEDIA_H

#include "ps3emu/ps3types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SailMediaIo {
    int  (*open)(void* io, u32 source);               /* 0 = opened */
    int  (*read)(void* io, u64 off, void* dst, u32 n); /* bytes read, 0 at the end, < 0 error */
    void (*close)(void* io);
    /* The movie has been played to its end. Runs on the worker with nothing
     * locked. Returns non-zero to go on with the worker's current file (after a
     * sail_media_open for the next one, or not, to repeat it). */
    int  (*ended)(void* io);
} SailMediaIo;

typedef struct SailMedia SailMedia;

SailMedia* sail_media_create(const SailMediaIo* io, void* ctx);

/* Open `source` (a number only the callbacks understand). header is the first
 * 2048 bytes of the file. 0, or negative when it cannot be played. */
int  sail_media_open(SailMedia* m, u32 source, const u8* header);
void sail_media_play(SailMedia* m, int paused);
void sail_media_pause(SailMedia* m, int paused);
void sail_media_stop(SailMedia* m);    /* back to the start, nothing queued */
void sail_media_close(SailMedia* m, int wait);   /* wait: the file is closed on return */

/* Size and channel count from the header; 0 when there is no such stream. */
void sail_media_info(SailMedia* m, u32* width, u32* height, u32* channels);

/* The newest picture due and not handed out yet: I420, free() it. 0 if none. */
u8*  sail_media_picture(SailMedia* m, u32* width, u32* height, u32* pts);

/* `samples` frames of interleaved float, silence where the movie has none.
 * Returns 1 and the time of the first one, or 0 when nothing is playing (out
 * is then not written). Playback follows the rate this is called at. */
int  sail_media_audio(SailMedia* m, float* out, u32 samples, u32* pts);

#ifdef __cplusplus
}
#endif
#endif
