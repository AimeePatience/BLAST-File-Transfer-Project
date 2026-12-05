/*
 * sender.c - BLAST file sender (Person A: Patience Divine Aimee IZERE)
 *
 * Usage: sender <file> <host> <port> [record_size] [M] [loss]
 *   record_size : 256 | 512 | 1024   (default 512)
 *   M           : records per blast, 200..10000 (default 2000)
 *   loss        : optional garbler drop probability 0..1
 *                 (overrides BLAST_LOSS env var)
 *
 * Phase 1: FILE_HDR -> FILE_HDR_ACK  (timeout + retransmit). FILE_HDR
 *          proposes M; the ACK carries the M the receiver grants, which
 *          may be smaller and is the one used.
 *          A reader thread (reader.c) fills the transport buffer from
 *          disk while this thread sends; a packet is sent with whatever
 *          records are available rather than waiting for the disk.
 * Phase 2: blasts of <= M records; each packet carries up to 16 records
 *          in up to 16 segments; IS_BLAST_OVER -> REC_MISS loop until
 *          the missing list is empty.
 * Phase 3: FIN (repeated, since there is no FIN ack), then stats report.
 *          The reported elapsed time covers phases 1-2 only.
 */
#define _GNU_SOURCE
#include "proto.h"
#include "net.h"
#include "garbler.h"
#include "reader.h"
#include "stats.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Staging area: a packet holds at most MAX_UDP_PAYLOAD bytes total.
 * With one segment the payload budget is
 * MAX_UDP_PAYLOAD - PKT_HDR_SIZE - SEG_SIZE; b_add() checks the real
 * budget dynamically as segments are added. */
#define STAGE_CAP (MAX_UDP_PAYLOAD - PKT_HDR_SIZE - SEG_SIZE)

typedef struct {
    int       net_fd;             /* UDP socket for sending packets */
    pkt_hdr_t h;                  /* header template for packets built */
    seg_t     segs[MAX_SEGMENTS]; /* segment list under construction */
    uint8_t   stage[STAGE_CAP];   /* record payload staging area */
    uint8_t   pkt[MAX_UDP_PAYLOAD];
    int       nseg;
    int       nrec;
    size_t    slen;
    uint32_t  cur_last;           /* last record index added */
} builder_t;

static void b_init(builder_t *b, int net_fd, uint8_t type,
                   uint32_t file_size, uint16_t record_size,
                   uint32_t blast_start, uint32_t blast_end) {
    memset(b, 0, sizeof(*b));
    b->net_fd  = net_fd;
    b->h.type        = type;
    b->h.record_size = record_size;
    b->h.file_size   = file_size;
    b->h.blast_start = blast_start;
    b->h.blast_end   = blast_end;
}

static void b_reset(builder_t *b) {
    b->nseg = 0;
    b->nrec = 0;
    b->slen = 0;
}

/* Send the packet currently staged in b (if any), then reset. */
static int b_flush(builder_t *b) {
    if (b->nrec == 0) return 0;
    pkt_hdr_t h = b->h;
    h.nseg = (uint8_t)b->nseg;
    hdr_swap(&h);
    size_t off = PKT_HDR_SIZE;
    memcpy(b->pkt, &h, PKT_HDR_SIZE);
    for (int i = 0; i < b->nseg; i++) {
        seg_t sg = b->segs[i];
        seg_swap(&sg);
        memcpy(b->pkt + off, &sg, SEG_SIZE);
        off += SEG_SIZE;
    }
    memcpy(b->pkt + off, b->stage, b->slen);
    off += b->slen;
    ssize_t r = net_send(b->net_fd, b->pkt, off, NULL);
    b_reset(b);
    if (r != (ssize_t)off) {
        fprintf(stderr, "sender: net_send failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

/* Add one record (record_size bytes at data) to the packet under
 * construction, flushing first if it does not fit. Returns 0/-1. */
static int b_add(builder_t *b, uint32_t rec_idx, const uint8_t *data) {
    uint16_t rs = b->h.record_size;
    int extends, need_seg;
    for (;;) {
        extends  = (b->nrec > 0) && (rec_idx == b->cur_last + 1);
        need_seg = !extends;
        uint32_t pnseg = (uint32_t)b->nseg + (need_seg ? 1u : 0u);
        int fits = (b->nrec < MAX_RECORDS_PER_PACKET) &&
                   (pnseg <= MAX_SEGMENTS) &&
                   (PKT_HDR_SIZE + pnseg * SEG_SIZE +
                    (uint32_t)b->slen + rs <= MAX_UDP_PAYLOAD);
        if (fits) break;
        if (b->nrec == 0) {
            /* empty packet: a single record must always fit */
            fprintf(stderr, "sender: record does not fit in packet\n");
            return -1;
        }
        if (b_flush(b) != 0) return -1;
    }
    if (need_seg) {
        b->segs[b->nseg].st  = rec_idx;
        b->segs[b->nseg].end = rec_idx;
        b->nseg++;
    } else {
        b->segs[b->nseg - 1].end = rec_idx;
    }
    memcpy(b->stage + b->slen, data, rs);
    b->slen += rs;
    b->nrec++;
    b->cur_last = rec_idx;
    return 0;
}

/* Add records s..e from the transport buffer to the builder. If the
 * disk has not delivered the next record yet, send what is already
 * packed instead of holding it back. Returns 0/-1. */
static int send_range(builder_t *b, reader_t *rd, uint32_t s, uint32_t e,
                      uint64_t *early) {
    for (uint32_t r = s; r <= e; r++) {
        if (!reader_ready(rd, r) && b->nrec > 0) {
            (*early)++;
            if (b_flush(b) != 0) return -1;
        }
        const uint8_t *data = reader_get(rd, r);
        if (!data || b_add(b, r, data) != 0) return -1;
    }
    return 0;
}

/* Wait until a packet of type `want` arrives or timeout_ms elapses.
 * Other packet types are consumed and ignored. Returns 1 on match,
 * 0 on timeout. */
static int wait_type(int fd, uint8_t want, uint8_t *buf, size_t cap,
                     int timeout_ms) {
    double end = blast_now_sec() + timeout_ms / 1000.0;
    for (;;) {
        int rem = (int)((end - blast_now_sec()) * 1000.0);
        if (rem <= 0) return 0;
        ssize_t r = net_recv(fd, buf, cap, rem, NULL, NULL);
        if (r <= 0) return 0;
        if (r >= (ssize_t)PKT_HDR_SIZE) {
            if (buf[0] == want) return 1;
        }
    }
}

/* Wait for the REC_MISS answering IS_BLAST_OVER(blast_start,blast_end)
 * with query sequence qseq. Stale REC_MISS packets (older rounds of the
 * same blast, or other blasts) are ignored. On success returns 1 and
 * fills `miss_len` with the received packet length. */
static int wait_rec_miss(int fd, uint32_t bstart, uint32_t bend,
                         uint32_t qseq, uint8_t *buf, size_t cap,
                         int timeout_ms, ssize_t *miss_len) {
    double end = blast_now_sec() + timeout_ms / 1000.0;
    for (;;) {
        int rem = (int)((end - blast_now_sec()) * 1000.0);
        if (rem <= 0) return 0;
        ssize_t r = net_recv(fd, buf, cap, rem, NULL, NULL);
        if (r <= 0) return 0;
        if (r >= (ssize_t)PKT_HDR_SIZE) {
            pkt_hdr_t h;
            memcpy(&h, buf, PKT_HDR_SIZE);
            hdr_swap(&h);
            /* the segment list must fit inside the datagram */
            if (h.type == PKT_REC_MISS &&
                h.blast_start == bstart && h.blast_end == bend &&
                h.param == qseq && pkt_body_off(&h) <= (uint32_t)r) {
                *miss_len = r;
                return 1;
            }
        }
    }
}

static int send_file_hdr(int fd, const pkt_hdr_t *h, const char *name) {
    uint8_t buf[512];
    pkt_hdr_t w = *h;
    hdr_swap(&w);
    memcpy(buf, &w, PKT_HDR_SIZE);
    strncpy((char *)buf + PKT_HDR_SIZE, name, MAX_FILENAME - 1);
    buf[PKT_HDR_SIZE + MAX_FILENAME - 1] = '\0';
    size_t len = PKT_HDR_SIZE + strlen((char *)buf + PKT_HDR_SIZE) + 1;
    return net_send(fd, buf, len, NULL) == (ssize_t)len ? 0 : -1;
}

static int send_control(int fd, const pkt_hdr_t *h) {
    pkt_hdr_t w = *h;
    hdr_swap(&w);
    ssize_t r = net_send(fd, &w, PKT_HDR_SIZE, NULL);
    return r == (ssize_t)PKT_HDR_SIZE ? 0 : -1;
}

static void usage(const char *p) {
    fprintf(stderr,
        "usage: %s <file> <host> <port> [record_size] [M] [loss]\n", p);
}

int main(int argc, char **argv) {
    if (argc < 4) { usage(argv[0]); return 1; }
    const char *path = argv[1];
    const char *host = argv[2];
    long port_l = atol(argv[3]);
    if (port_l < 1 || port_l > 65535) {
        fprintf(stderr, "sender: bad port %s\n", argv[3]);
        return 1;
    }
    uint16_t port = (uint16_t)port_l;
    long rs_l = argc > 4 ? atol(argv[4]) : DEFAULT_RECORD_SIZE;
    uint16_t record_size = (rs_l > 0 && rs_l <= 65535) ? (uint16_t)rs_l : 0;
    uint32_t M = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 10) : DEFAULT_M;
    double loss = argc > 6 ? atof(argv[6]) : -1.0;

    if (!valid_record_size(record_size)) {
        fprintf(stderr, "sender: record_size must be 256, 512 or 1024\n");
        return 1;
    }
    if (M < M_MIN) M = M_MIN;
    if (M > M_MAX) M = M_MAX;
    garbler_init(loss);

    /* basename only: never leak local path to the receiver */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
#ifdef _WIN32
    { const char *b2 = strrchr(base, '\\'); if (b2) base = b2 + 1; }
#endif
    if (strlen(base) >= MAX_FILENAME) {
        fprintf(stderr, "sender: file name too long\n");
        return 1;
    }

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "sender: cannot stat %s: %s\n", path, strerror(errno));
        return 1;
    }
    if ((uint64_t)st.st_size > UINT32_MAX) {
        fprintf(stderr, "sender: %s is larger than 4 GiB, which the 32-bit "
                        "file_size field cannot describe\n", path);
        return 1;
    }
    uint32_t file_size = (uint32_t)st.st_size;
    int file_fd = open(path, O_RDONLY);
    if (file_fd < 0) {
        fprintf(stderr, "sender: open %s: %s\n", path, strerror(errno));
        return 1;
    }

    int net_fd = udp_socket();
    if (net_fd < 0 || udp_connect_host(net_fd, host, port) != 0) {
        fprintf(stderr, "sender: cannot reach %s:%u\n", host, port);
        close(file_fd);
        return 1;
    }

    double t0 = blast_now_sec();
    uint8_t rbuf[MAX_UDP_PAYLOAD + 64];

    /* ---------- Phase 1: connection setup ---------- */
    pkt_hdr_t fh;
    memset(&fh, 0, sizeof(fh));
    fh.type        = PKT_FILE_HDR;
    fh.record_size = record_size;
    fh.file_size   = file_size;
    fh.param       = M;

    int acked = 0;
    uint32_t granted = 0;
    for (int i = 0; i < MAX_RETRIES && !acked; i++) {
        if (i > 0) g_stats.retransmits++;
        if (send_file_hdr(net_fd, &fh, base) != 0) {
            fprintf(stderr, "sender: FILE_HDR send failed\n");
            close(file_fd); close(net_fd);
            return 1;
        }
        if (wait_type(net_fd, PKT_FILE_HDR_ACK, rbuf,
                      sizeof(rbuf), FILE_HDR_TIMEOUT_MS)) {
            pkt_hdr_t ah;
            memcpy(&ah, rbuf, PKT_HDR_SIZE);
            hdr_swap(&ah);
            /* the grant must be in range and no larger than proposed */
            if (ah.record_size == record_size && ah.file_size == file_size &&
                ah.param >= M_MIN && ah.param <= M) {
                granted = ah.param;
                acked = 1;
            }
        }
    }
    if (!acked) {
        fprintf(stderr, "sender: FILE_HDR_ACK timeout, aborting\n");
        close(file_fd); close(net_fd);
        return 1;
    }
    fprintf(stderr, "sender: connection setup OK (M=%u, proposed %u, "
                    "rec=%u, size=%u)\n", granted, M, record_size, file_size);
    M = granted;

    /* ---------- Phase 2: blasts ---------- */
    uint32_t total = total_records(file_size, record_size);
    builder_t b;
    int failed = 0;
    uint64_t early = 0;     /* packets sent early because disk was behind */
    /* room for the unacknowledged blast plus one blast of read-ahead */
    reader_t *rd = reader_start(file_fd, record_size, total, 2 * M);
    if (!rd) {
        fprintf(stderr, "sender: cannot start disk reader\n");
        close(file_fd); close(net_fd);
        return 1;
    }

    for (uint32_t bstart = 0; bstart < total && !failed; ) {
        uint32_t bend = bstart + M - 1;
        if (bend >= total) bend = total - 1;

        /* send the blast */
        b_init(&b, net_fd, PKT_DATA, file_size, record_size, bstart, bend);
        if (send_range(&b, rd, bstart, bend, &early) != 0) failed = 1;
        if (!failed && b_flush(&b) != 0) failed = 1;
        if (failed) break;

        /* IS_BLAST_OVER / REC_MISS recovery loop. qseq numbers each
         * query so stale REC_MISS answers are ignored. */
        int done = 0;
        int timeouts = 0;
        int wait_ms = BLAST_OVER_TIMEOUT_MS;   /* backs off on silence */
        uint32_t qseq = 0;
        while (!done && !failed) {
            pkt_hdr_t q;
            memset(&q, 0, sizeof(q));
            q.type        = PKT_IS_BLAST_OVER;
            q.record_size = record_size;
            q.file_size   = file_size;
            q.blast_start = bstart;
            q.blast_end   = bend;
            q.param       = ++qseq;
            if (send_control(net_fd, &q) != 0) { failed = 1; break; }

            ssize_t mlen = 0;
            if (wait_rec_miss(net_fd, bstart, bend, qseq, rbuf,
                              sizeof(rbuf), wait_ms, &mlen)) {
                timeouts = 0;
                wait_ms = BLAST_OVER_TIMEOUT_MS;
                pkt_hdr_t mh;
                memcpy(&mh, rbuf, PKT_HDR_SIZE);
                hdr_swap(&mh);
                if (mh.nseg == 0) { done = 1; break; }
                /* resend the missing ranges */
                for (uint16_t i = 0; i < mh.nseg && !failed; i++) {
                    seg_t sg;
                    memcpy(&sg, rbuf + PKT_HDR_SIZE + (size_t)i * SEG_SIZE,
                           SEG_SIZE);
                    seg_swap(&sg);
                    uint32_t s = sg.st, e = sg.end;
                    /* only this blast is still held in the buffer */
                    if (s > e || s < bstart || e > bend) continue;
                    if (send_range(&b, rd, s, e, &early) != 0) failed = 1;
                }
                if (b_flush(&b) != 0) failed = 1;
            } else {
                /* REC_MISS (or the IS_BLAST_OVER itself) was lost:
                 * retransmit the query. */
                g_stats.retransmits++;
                if (wait_ms < BLAST_OVER_TIMEOUT_MAX) {
                    wait_ms *= 2;
                    if (wait_ms > BLAST_OVER_TIMEOUT_MAX)
                        wait_ms = BLAST_OVER_TIMEOUT_MAX;
                }
                if (++timeouts >= MAX_QUERY_RETRIES) {
                    fprintf(stderr, "sender: IS_BLAST_OVER timeout x%d\n",
                            timeouts);
                    failed = 1;
                }
            }
        }
        bstart = bend + 1;
        if (!failed) reader_release(rd, bstart);
        fprintf(stderr, "\rsender: %u/%u records blasted   ",
                bstart < total ? bstart : total, total);
    }
    fprintf(stderr, "\n");

    /* Throughput is measured before the FIN burst so fixed teardown
     * delay does not pollute the numbers. */
    double elapsed = blast_now_sec() - t0;

    /* ---------- Phase 3: disconnect ---------- */
    if (!failed) {
        pkt_hdr_t fin;
        memset(&fin, 0, sizeof(fin));
        fin.type        = PKT_FIN;
        fin.record_size = record_size;
        fin.file_size   = file_size;
        /* no FIN ack exists, so repeat it in case the garbler drops it */
        for (int i = 0; i < FIN_REPEATS; i++) {
            send_control(net_fd, &fin);
            usleep(FIN_GAP_MS * 1000);
        }
    }

    reader_stop(rd);
    fprintf(stderr, "sender: early_flushes=%llu\n",
            (unsigned long long)early);
    stats_report("sender", elapsed, file_size);

    close(file_fd);
    close(net_fd);
    return failed ? 1 : 0;
}
