/* audio_hold.h: marks, the decision to wait, and a MultiStream-like writer with
 * one late round against a ring, with and without the wait. No runtime, no host
 * audio. */
#include "../audio_hold.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); return 1; } } while (0)
#define SAMPLES 256u
#define RING 8u
#define PERIOD 5333333ull

static float s_ring[RING][SAMPLES * 2];
static void fill(float* b) { for (unsigned i = 0; i < SAMPLES * 2; i++) memcpy(b + i, "\x3f\x00\x00\x00", 4); }

/* The writer fills two blocks per round at its own index and, like MultiStream,
 * takes read index == write index for a full ring; round 20 comes 7 ms late.
 * hold: 0 no wait, 1 for the current block only, 2 as the mixer does. Returns
 * how many blocks were played empty. */
static unsigned play(int hold)
{
    audio_hold_port port = { 0 };
    uint64_t t = 0, next_write = 0;
    unsigned write = 0, empty = 0, round = 0;
    for (unsigned i = 0; i < RING; i++) audio_hold_clear(s_ring[i], SAMPLES, 2);
    for (unsigned read = 0; read < 200; read++) {
        const uint64_t deadline = (read + 1) * PERIOD;
        if (t < deadline) t = deadline;
        const uint64_t since = t;
        for (;;) {
            while (next_write <= t && (read != write || !write)) {
                fill(s_ring[write++ % RING]);
                fill(s_ring[write++ % RING]);
                next_write += 2 * PERIOD;
                ++round;
                if (round == 20) next_write += 7000000;
                if (round == 21) next_write -= 7000000;
            }
            if (!hold || !audio_hold_late(&port, audio_hold_ready(s_ring[read % RING], SAMPLES, 2),
                                          hold == 1 || audio_hold_ready(s_ring[(read + 1) % RING], SAMPLES, 2)) ||
                !audio_hold_wait(since, t, 8, true)) break;
            t += 500000;
        }
        const bool ready = audio_hold_ready(s_ring[read % RING], SAMPLES, 2);
        if (!ready) empty++;
        audio_hold_mixed(&port, ready, hold == 2 && audio_hold_ready(s_ring[(read + 1) % RING], SAMPLES, 2), t);
        audio_hold_clear(s_ring[read % RING], SAMPLES, 2);
    }
    return empty;
}

int main(void)
{
    for (unsigned ch = 2; ch <= 8; ch += 6) {
        float* b = malloc(SAMPLES * ch * sizeof(float));
        audio_hold_clear(b, SAMPLES, ch);
        CHECK(!audio_hold_ready(b, SAMPLES, ch));
        for (unsigned i = 0; i < SAMPLES * ch; i++) CHECK(!audio_hold_sounds(b + i));
        memset(b, 0, (SAMPLES - 1) * ch * sizeof(float));       /* written up to the last sample */
        CHECK(!audio_hold_ready(b, SAMPLES, ch));
        memset(b, 0, SAMPLES * ch * sizeof(float));             /* written silence is ready */
        CHECK(audio_hold_ready(b, SAMPLES, ch));
        memcpy(b, "\x3f\x00\x00\x00", 4);
        CHECK(audio_hold_sounds(b));
        free(b);
    }

    audio_hold_port p = { 0 };
    CHECK(!audio_hold_late(&p, false, false));                  /* never filled: no wait */
    audio_hold_mixed(&p, true, false, 1000);                    /* a port that is never ahead */
    CHECK(audio_hold_late(&p, false, false) && !audio_hold_late(&p, true, false));
    audio_hold_mixed(&p, true, true, 1500);                     /* one that is */
    CHECK(audio_hold_late(&p, true, false) && !audio_hold_late(&p, true, true));
    audio_hold_mixed(&p, false, false, 2000);                   /* waited in vain */
    CHECK(!audio_hold_late(&p, false, false));
    audio_hold_mixed(&p, true, true, 3000);
    CHECK(!audio_hold_late(&p, false, false));                  /* quiet time */
    audio_hold_mixed(&p, true, true, 2000 + AUDIO_HOLD_QUIET_NS);
    CHECK(audio_hold_late(&p, false, true) && audio_hold_late(&p, true, false));

    CHECK(audio_hold_wait(0, AUDIO_HOLD_MAX_NS - 1, 0, false));
    CHECK(!audio_hold_wait(0, AUDIO_HOLD_MAX_NS, 9, true));
    CHECK(audio_hold_wait(0, 1, AUDIO_HOLD_QUEUE_BLOCKS, true));
    CHECK(!audio_hold_wait(0, 1, AUDIO_HOLD_QUEUE_BLOCKS - 1, true));

    const unsigned none = play(0), current = play(1), ahead = play(2);
    printf("one round 7 ms late: %u empty blocks without a wait, %u when waiting on the current block, %u one block early\n",
           none, current, ahead);
    CHECK(none > 0 && current > 0 && ahead == 0);
    puts("audio hold: passed");
    return 0;
}
