#define _GNU_SOURCE
#include "garbler.h"
#include "stats.h"

#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static double g_loss = 0.0;

void garbler_init(double loss) {
    if (loss < 0.0) {
        const char *e = getenv("BLAST_LOSS");
        loss = e ? atof(e) : 0.0;
    }
    if (loss < 0.0) loss = 0.0;
    if (loss > 1.0) loss = 1.0;
    g_loss = loss;
    srand((unsigned)(time(NULL) ^ (getpid() << 16) ^ (uintptr_t)&loss));
}

int garbler_should_drop(void) {
    if (g_loss <= 0.0) return 0;
    if (g_loss >= 1.0) { g_stats.pkts_dropped++; return 1; }
    if ((double)rand() / ((double)RAND_MAX + 1.0) < g_loss) {
        g_stats.pkts_dropped++;
        return 1;
    }
    return 0;
}
