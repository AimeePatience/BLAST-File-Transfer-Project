/*
 * stats.h - transfer statistics shared by sender and receiver.
 * Person C owns stats.c.
 */
#ifndef BLAST_STATS_H
#define BLAST_STATS_H

#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef struct {
    uint64_t pkts_sent;      /* UDP payloads handed to the network */
    uint64_t pkts_dropped;   /* payloads the garbler threw away */
    uint64_t pkts_recv;      /* UDP payloads received */
    uint64_t retransmits;    /* FILE_HDR / IS_BLAST_OVER retransmissions */
    uint64_t pkts_bad;       /* received datagrams failing the checksum */
    uint64_t pkts_corrupted; /* datagrams the garbler bit-flipped */
    uint64_t data_bytes;     /* UDP payload bytes handed to the network */
} blast_stats_t;

extern blast_stats_t g_stats;

static inline double blast_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void stats_report(const char *who, double elapsed_sec, uint64_t file_bytes);

#endif /* BLAST_STATS_H */
