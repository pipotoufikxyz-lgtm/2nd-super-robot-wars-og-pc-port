/*
 * ps3recomp - cellAudio: wait a moment for a block the guest has not written yet
 *
 * A guest mixer that runs on its own sleep (Sony MultiStream: two blocks per
 * round, 8 ms of sleep in between) may come a few ms late when the host is
 * busy. Playing the empty block does not cost one block but a whole ring: the
 * read index has passed the writer, whose next blocks are then read a full turn
 * later. The device still has several blocks queued at that moment, so the
 * mixer can wait for the writer instead.
 *
 * It has to wait one block early. With the read index on the writer's own next
 * block the ring looks full to MultiStream and it writes nothing until the index
 * moves. So a port that has been writing ahead is also waited for when the block
 * after this one is missing. A port that writes the block at the read index
 * after each event is never ahead, and only its current block counts.
 *
 * A consumed block is cleared to zero except for a few marks: -0.0f, which is
 * silence too and adds like zero. A block is ready when no mark is left.
 */

#ifndef PS3RECOMP_AUDIO_HOLD_H
#define PS3RECOMP_AUDIO_HOLD_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define AUDIO_HOLD_MARKS        5U
#define AUDIO_HOLD_MAX_NS       20000000ULL    /* under the 4 periods after which audio_pace.h restarts */
#define AUDIO_HOLD_QUIET_NS     100000000ULL   /* after a wait in vain: no further wait for this long */
#define AUDIO_HOLD_QUEUE_BLOCKS 3U             /* WASAPI takes about two at a time */

/* Per port. Zero-initialized: nothing is waited for until a block was filled. */
typedef struct audio_hold_port {
    bool     expected;        /* the last block was filled, so the next should be */
    bool     expected_ahead;  /* and so was the one after it */
    uint64_t quiet_until_ns;
} audio_hold_port;

/* First channel (front left), first to last sample. */
static inline uint32_t audio_hold_mark_pos(uint32_t i, uint32_t samples, uint32_t channels)
{
    return (i * (samples - 1) / (AUDIO_HOLD_MARKS - 1)) * channels;
}

/* block: guest memory, big-endian floats */
static inline void audio_hold_clear(float* block, uint32_t samples, uint32_t channels)
{
    static const unsigned char mark[4] = { 0x80, 0, 0, 0 };
    memset(block, 0, (size_t)samples * channels * sizeof(float));
    for (uint32_t i = 0; i < AUDIO_HOLD_MARKS; i++)
        memcpy(block + audio_hold_mark_pos(i, samples, channels), mark, 4);
}

static inline bool audio_hold_ready(const float* block, uint32_t samples, uint32_t channels)
{
    static const unsigned char mark[4] = { 0x80, 0, 0, 0 };
    for (uint32_t i = 0; i < AUDIO_HOLD_MARKS; i++)
        if (!memcmp(block + audio_hold_mark_pos(i, samples, channels), mark, 4)) return false;
    return true;
}

/* A big-endian guest sample that is neither 0.0f nor -0.0f. */
static inline bool audio_hold_sounds(const float* sample)
{
    const unsigned char* b = (const unsigned char*)sample;
    return ((b[0] & 0x7F) | b[1] | b[2] | b[3]) != 0;
}

static inline bool audio_hold_late(const audio_hold_port* port, bool ready, bool ahead)
{
    return (port->expected && !ready) || (port->expected_ahead && !ahead);
}

/* The block is being mixed, ready or not. */
static inline void audio_hold_mixed(audio_hold_port* port, bool ready, bool ahead, uint64_t now_ns)
{
    if (audio_hold_late(port, ready, ahead))
        port->quiet_until_ns = now_ns + AUDIO_HOLD_QUIET_NS;
    port->expected = ready && now_ns >= port->quiet_until_ns;
    port->expected_ahead = port->expected && ahead;
}

/* Go on waiting? queued_blocks is ignored without a device. */
static inline bool audio_hold_wait(uint64_t since_ns, uint64_t now_ns, uint32_t queued_blocks, bool has_device)
{
    return now_ns - since_ns < AUDIO_HOLD_MAX_NS &&
           (!has_device || queued_blocks >= AUDIO_HOLD_QUEUE_BLOCKS);
}

#endif /* PS3RECOMP_AUDIO_HOLD_H */
