#define _GNU_SOURCE
#include "garbler.h"
#include "stats.h"

#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static double g_loss = 0.0;
static double g_corrupt = 0.0;

static double clamp01(double v) { return v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v; }

static double urand(void) {
    return (double)rand() / ((double)RAND_MAX + 1.0);
}

void garbler_init(double loss) {
    if (loss < 0.0) {
        const char *e = getenv("BLAST_LOSS");
        loss = e ? atof(e) : 0.0;
    }
    g_loss = clamp01(loss);
    const char *c = getenv("BLAST_CORRUPT");
    g_corrupt = c ? clamp01(atof(c)) : 0.0;
    /* sender and receiver may start in the same second: mix pid + stack */
    srand((unsigned)(time(NULL) ^ ((unsigned)getpid() << 16) ^
                     (unsigned)(uintptr_t)&loss));
}

int garbler_should_drop(void) {
    if (g_loss <= 0.0) return 0;
    if (g_loss >= 1.0 || urand() < g_loss) {
        g_stats.pkts_dropped++;
        return 1;
    }
    return 0;
}

void garbler_maybe_corrupt(void *buf, size_t len) {
    if (g_corrupt <= 0.0 || len == 0) return;
    if (urand() < g_corrupt) {
        size_t i = (size_t)rand() % len;
        ((uint8_t *)buf)[i] ^= (uint8_t)(1u << (rand() & 7));
        g_stats.pkts_corrupted++;
    }
}
