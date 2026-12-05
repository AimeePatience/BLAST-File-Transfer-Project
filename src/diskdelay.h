/*
 * diskdelay.h - optional slow-disk simulation for testing the buffering.
 * BLAST_DISK_DELAY_US=n makes the disk threads sleep n microseconds per
 * record they read or segment they write. Unset (default): no delay.
 */
#ifndef BLAST_DISKDELAY_H
#define BLAST_DISKDELAY_H

#include <stdlib.h>
#include <time.h>

static inline long disk_delay_us(void) {
    const char *e = getenv("BLAST_DISK_DELAY_US");
    long v = e ? atol(e) : 0;
    return v > 0 ? v : 0;
}

static inline void disk_delay(long us) {
    if (us <= 0) return;
    struct timespec ts = { us / 1000000, (us % 1000000) * 1000L };
    nanosleep(&ts, NULL);
}

#endif /* BLAST_DISKDELAY_H */
