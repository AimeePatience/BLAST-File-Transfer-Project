/*
 * receiver.c - BLAST file receiver (Person B: Hirwa Divin IRADUKUNDA)
 *
 * Usage: receiver <port> [linger_sec] [loss]
 *   linger_sec : how long to stay up after FIN to answer retransmitted
 *                IS_BLAST_OVER queries (default 5)
 *   loss       : optional garbler drop probability 0..1
 *                 (overrides BLAST_LOSS env var)
 *
 * Phase 1: FILE_HDR -> create output file -> FILE_HDR_ACK
 *          (duplicate FILE_HDRs are re-ACKed).
 * Phase 2: DATA packets are written to disk with pwrite() at
 *          record_offset = st_rec * record_size; a per-file received
 *          bitmap tracks which records arrived. IS_BLAST_OVER(Mst,Mfin)
 *          is answered with REC_MISS listing the missing record ranges
 *          (empty list when the blast is complete). Duplicate and
 *          out-of-order packets are tolerated because pwrite is
 *          idempotent and everything is keyed by record number.
 * Phase 3: on FIN, linger for linger_sec answering IS_BLAST_OVER,
 *          then exit.
 */
#define _GNU_SOURCE
#include "proto.h"
#include "net.h"
#include "garbler.h"
#include "stats.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RECV_CAP (MAX_UDP_PAYLOAD + 64)
#define IDLE_TIMEOUT_MS 10000

typedef struct {
    int       sock;
    int       file_fd;
    struct sockaddr_in peer;   /* address of the file sender */
    socklen_t peer_len;
    int       have_peer;
    char      path[512];
    uint32_t  file_size;
    uint16_t  record_size;
    uint32_t  total;        /* total records in file */
    uint8_t  *bitmap;       /* 1 bit per record: received? */
    int       active;
} rx_ctx;

static int bitmap_get(const rx_ctx *c, uint32_t rec) {
    return (c->bitmap[rec >> 3] >> (rec & 7)) & 1;
}

static void bitmap_set(rx_ctx *c, uint32_t rec) {
    c->bitmap[rec >> 3] |= (uint8_t)(1u << (rec & 7));
}

static void rx_close_file(rx_ctx *c) {
    if (c->file_fd >= 0) { close(c->file_fd); c->file_fd = -1; }
    free(c->bitmap);
    c->bitmap = NULL;
    c->active = 0;
}

static int send_pkt(rx_ctx *c, const void *buf, size_t len) {
    ssize_t r = net_send(c->sock, buf, len,
                         c->have_peer ? &c->peer : NULL);
    return r == (ssize_t)len ? 0 : -1;
}

/* Sanitize the requested filename: basename only, no "."/"..". */
static const char *safe_name(const char *name) {
    const char *base = strrchr(name, '/');
    if (base) name = base + 1;
    base = strrchr(name, '\\');
    if (base) name = base + 1;
    if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) return NULL;
    if (strlen(name) >= MAX_FILENAME) return NULL;
    return name;
}

/* Handle FILE_HDR: (re)create the output file and bitmap, then ACK. */
static int handle_file_hdr(rx_ctx *c, const uint8_t *buf, ssize_t len) {
    if (len < (ssize_t)(PKT_HDR_SIZE + 1)) return -1;
    pkt_hdr_t h;
    memcpy(&h, buf, PKT_HDR_SIZE);
    if (!valid_record_size(h.record_size)) {
        fprintf(stderr, "receiver: bad record_size %u\n", h.record_size);
        return -1;
    }
    const char *name = safe_name((const char *)buf + PKT_HDR_SIZE);
    if (!name) {
        fprintf(stderr, "receiver: bad filename in FILE_HDR\n");
        return -1;
    }

    rx_close_file(c);
    c->file_fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (c->file_fd < 0) {
        fprintf(stderr, "receiver: cannot create %s: %s\n",
                name, strerror(errno));
        return -1;
    }
    snprintf(c->path, sizeof(c->path), "%s", name);
    c->file_size    = h.file_size;
    c->record_size  = h.record_size;
    c->total        = total_records(h.file_size, h.record_size);
    size_t bmp_bytes = ((size_t)c->total + 7) / 8;
    c->bitmap = bmp_bytes ? calloc(bmp_bytes, 1) : NULL;
    if (bmp_bytes && !c->bitmap) {
        fprintf(stderr, "receiver: bitmap alloc failed\n");
        rx_close_file(c);
        return -1;
    }
    c->active = 1;
    g_stats.data_bytes = h.file_size;
    fprintf(stderr, "receiver: FILE_HDR '%s' size=%u rec=%u M=%u\n",
            name, h.file_size, h.record_size, h.param);

    /* FILE_HDR_ACK echoes the negotiated parameters */
    pkt_hdr_t ack;
    memset(&ack, 0, sizeof(ack));
    ack.type        = PKT_FILE_HDR_ACK;
    ack.record_size = h.record_size;
    ack.file_size   = h.file_size;
    ack.param       = h.param;
    return send_pkt(c, &ack, PKT_HDR_SIZE);
}

/* Handle a DATA packet: pwrite() each segment at its record offset
 * and mark the records in the bitmap. */
static int handle_data(rx_ctx *c, const uint8_t *buf, ssize_t len) {
    if (!c->active) return 0;               /* no file open yet: ignore */
    pkt_hdr_t h;
    memcpy(&h, buf, PKT_HDR_SIZE);
    if (h.record_size != c->record_size || h.file_size != c->file_size)
        return 0;                           /* not part of this transfer */
    if (h.nseg == 0 || h.nseg > MAX_SEGMENTS) return 0;
    uint32_t off = pkt_body_off(&h);
    if ((uint64_t)off > (uint64_t)len) return 0;

    const seg_t *segs = (const seg_t *)(buf + PKT_HDR_SIZE);

    /* validate every segment before touching disk */
    uint64_t need = 0;
    for (int i = 0; i < h.nseg; i++) {
        if (segs[i].st > segs[i].end || segs[i].end >= c->total) return 0;
        need += (uint64_t)(segs[i].end - segs[i].st + 1) * h.record_size;
    }
    if ((uint64_t)off + need > (uint64_t)len) return 0;

    const uint8_t *cur = buf + off;
    for (int i = 0; i < h.nseg; i++) {
        uint32_t st = segs[i].st, en = segs[i].end;
        uint32_t nrec = en - st + 1;
        uint64_t file_off = (uint64_t)st * h.record_size;
        uint64_t avail = c->file_size > file_off
                       ? c->file_size - file_off : 0;
        uint64_t wlen = (uint64_t)nrec * h.record_size;
        if (wlen > avail) wlen = avail;      /* last record may be short */
        if (wlen > 0) {
            ssize_t w = pwrite(c->file_fd, cur, wlen, (off_t)file_off);
            if (w != (ssize_t)wlen) {
                fprintf(stderr, "receiver: pwrite failed: %s\n",
                        strerror(errno));
                return -1;
            }
        }
        for (uint32_t r = st; r <= en; r++) bitmap_set(c, r);
        cur += (size_t)nrec * h.record_size;
    }
    return 0;
}

/* Build and send REC_MISS for blast [q->blast_start, q->blast_end].
 * Reports up to MAX_SEGMENTS missing ranges; if more remain, the next
 * IS_BLAST_OVER round reports the rest (the loop converges). */
static int send_rec_miss(rx_ctx *c, const pkt_hdr_t *q) {
    uint8_t buf[PKT_HDR_SIZE + MAX_REC_MISS_SEGMENTS * SEG_SIZE];
    pkt_hdr_t *h = (pkt_hdr_t *)buf;
    memset(h, 0, sizeof(*h));
    h->type        = PKT_REC_MISS;
    h->record_size = c->record_size;
    h->file_size   = c->file_size;
    h->blast_start = q->blast_start;
    h->blast_end   = q->blast_end;
    h->param       = q->param;   /* echo query sequence number */

    seg_t *segs = (seg_t *)(buf + PKT_HDR_SIZE);
    uint8_t nseg = 0;

    if (c->active && c->total > 0) {
        uint32_t lo = q->blast_start, hi = q->blast_end;
        if (hi >= c->total) hi = c->total - 1;
        for (uint32_t r = lo; r <= hi && nseg < MAX_REC_MISS_SEGMENTS; r++) {
            if (bitmap_get(c, r)) continue;
            uint32_t run_end = r;
            while (run_end + 1 <= hi && !bitmap_get(c, run_end + 1))
                run_end++;
            segs[nseg].st  = r;
            segs[nseg].end = run_end;
            nseg++;
            r = run_end;
        }
    }
    h->nseg = nseg;
    size_t len = PKT_HDR_SIZE + (size_t)nseg * SEG_SIZE;
    return send_pkt(c, buf, len);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <port> [linger_sec] [loss]\n", argv[0]);
        return 1;
    }
    uint16_t port = (uint16_t)atoi(argv[1]);
    int linger_sec = argc > 2 ? atoi(argv[2]) : DEFAULT_LINGER_SEC;
    double loss = argc > 3 ? atof(argv[3]) : -1.0;
    garbler_init(loss);

    rx_ctx c;
    memset(&c, 0, sizeof(c));
    c.sock = -1;
    c.file_fd = -1;

    c.sock = udp_socket();
    if (c.sock < 0 || udp_bind(c.sock, port) != 0) {
        fprintf(stderr, "receiver: cannot bind port %u: %s\n",
                port, strerror(errno));
        return 1;
    }
    fprintf(stderr, "receiver: listening on UDP port %u\n", port);

    double t0 = blast_now_sec();
    uint8_t buf[RECV_CAP];
    int done = 0;

    while (!done) {
        ssize_t len = net_recv(c.sock, buf, sizeof(buf), IDLE_TIMEOUT_MS,
                               &c.peer, &c.peer_len);
        if (len > 0) c.have_peer = 1;
        if (len <= 0) continue;               /* idle: keep waiting */
        if (len < (ssize_t)PKT_HDR_SIZE) continue;

        pkt_hdr_t h;
        memcpy(&h, buf, PKT_HDR_SIZE);

        switch (h.type) {
        case PKT_FILE_HDR:
            handle_file_hdr(&c, buf, len);
            break;

        case PKT_DATA:
            if (handle_data(&c, buf, len) != 0) {
                fprintf(stderr, "receiver: DATA handling failed\n");
            }
            break;

        case PKT_IS_BLAST_OVER:
            /* answered identically during Phase 2 and the FIN linger */
            send_rec_miss(&c, &h);
            break;

        case PKT_FIN:
            done = 1;
            break;

        default:
            break;                             /* FILE_HDR_ACK, REC_MISS: ignore */
        }
    }

    /* ---------- Phase 3: linger, answering IS_BLAST_OVER retransmits -- */
    fprintf(stderr, "receiver: FIN received, lingering %ds\n", linger_sec);
    double deadline = blast_now_sec() + linger_sec;
    while (blast_now_sec() < deadline) {
        int rem = (int)((deadline - blast_now_sec()) * 1000.0);
        if (rem <= 0) break;
        ssize_t len = net_recv(c.sock, buf, sizeof(buf), rem,
                               &c.peer, &c.peer_len);
        if (len > 0) c.have_peer = 1;
        if (len <= 0) break;
        if (len < (ssize_t)PKT_HDR_SIZE) continue;
        pkt_hdr_t h;
        memcpy(&h, buf, PKT_HDR_SIZE);
        switch (h.type) {
        case PKT_IS_BLAST_OVER:
            send_rec_miss(&c, &h);
            break;
        case PKT_DATA:
            handle_data(&c, buf, len);
            break;
        case PKT_FILE_HDR:
            handle_file_hdr(&c, buf, len);   /* stray duplicate setup */
            break;
        default:
            break;
        }
    }

    rx_close_file(&c);
    close(c.sock);
    double elapsed = blast_now_sec() - t0;
    stats_report("receiver", elapsed, c.file_size);
    return 0;
}
