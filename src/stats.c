#define _GNU_SOURCE
#include "stats.h"

blast_stats_t g_stats;

void stats_report(const char *who, double elapsed_sec, uint64_t file_bytes) {
    double mb = (double)file_bytes / 1048576.0;
    double mbps = elapsed_sec > 0.0 ? mb / elapsed_sec : 0.0;
    fprintf(stderr,
        "[%s] elapsed=%.2fs file=%.2fMB sent=%llu dropped=%llu recv=%llu "
        "retrans=%llu bad=%llu corrupted=%llu throughput=%.3fMB/s\n",
        who, elapsed_sec, mb,
        (unsigned long long)g_stats.pkts_sent,
        (unsigned long long)g_stats.pkts_dropped,
        (unsigned long long)g_stats.pkts_recv,
        (unsigned long long)g_stats.retransmits,
        (unsigned long long)g_stats.pkts_bad,
        (unsigned long long)g_stats.pkts_corrupted,
        mbps);
}
