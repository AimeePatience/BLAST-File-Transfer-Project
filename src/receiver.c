/*
 * receiver.c - BLAST file receiver (Person B: Hirwa Divin IRADUKUNDA)
 *
 * Usage: receiver <port> [linger_sec] [loss] [max_M]
 *   linger_sec : how long to stay up after FIN to answer retransmitted
 *                IS_BLAST_OVER queries (default 5)
 *   loss       : optional garbler drop probability 0..1
 *                 (overrides BLAST_LOSS env var)
 *   max_M      : largest blast this receiver will grant (or env
 *                BLAST_MAX_M). Default: what its socket buffer can hold.
 *
 * Phase 1: FILE_HDR -> create output file -> FILE_HDR_ACK
 *          (duplicate FILE_HDRs are re-ACKed).
 * Phase 2: DATA segments are queued to a disk-writer thread (writer.c),
 *          which pwrite()s them at
 *          record_offset = st_rec * record_size; a per-file received
 *          bitmap tracks which records arrived. IS_BLAST_OVER(Mst,Mfin)
 *          is answered with REC_MISS listing the missing record ranges
 *          (empty list when the blast is complete). Duplicate and
 *          out-of-order packets are tolerated because pwrite is
 *          idempotent and everything is keyed by record number.
 * Phase 3: on FIN, linger for linger_sec answering IS_BLAST_OVER,
 *          then exit. Exit status is 0 only if every record arrived.
 *
 * Robustness: only the address that sent the first FILE_HDR is served;
 * a duplicate FILE_HDR for the transfer in progress is just re-ACKed
 * (never truncates the file); and if the sender goes silent for
 * RX_IDLE_ABORT_SEC mid-transfer the receiver gives up.
 */
#define _GNU_SOURCE
#include "proto.h"
#include "net.h"
#include "garbler.h"
#include "writer.h"
#include "stats.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RECV_CAP (MAX_UDP_PAYLOAD + 64)
#define POLL_MS 1000
/* approximate kernel buffer charge for one queued datagram */
#define SKB_TRUESIZE 2304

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
    uint32_t  m_req;        /* M proposed in FILE_HDR */
    uint32_t  m_grant;      /* M granted in FILE_HDR_ACK */
    uint32_t  m_limit;      /* configured max_M, 0 = from socket buffer */
    writer_t *writer;       /* disk-writer thread and its queue */
    int       io_error;     /* a disk write failed */
    uint32_t  nrecv;        /* distinct records received so far */
} rx_ctx;

static int bitmap_get(const rx_ctx *c, uint32_t rec) {
    return (c->bitmap[rec >> 3] >> (rec & 7)) & 1;
}

static void bitmap_set(rx_ctx *c, uint32_t rec) {
    uint8_t bit = (uint8_t)(1u << (rec & 7));
    if (!(c->bitmap[rec >> 3] & bit)) { c->bitmap[rec >> 3] |= bit; c->nrecv++; }
}

static int same_peer(const rx_ctx *c, const struct sockaddr_in *a) {
    return c->have_peer && a->sin_addr.s_addr == c->peer.sin_addr.s_addr &&
           a->sin_port == c->peer.sin_port;
}

static void send_ack(rx_ctx *c);

/* Largest M this receiver can absorb. The sender fires a whole blast
 * without waiting, so the limit is how many datagrams the socket buffer
 * holds while we are busy. */
static uint32_t buffer_limit_m(const rx_ctx *c, uint16_t record_size) {
    if (c->m_limit) return c->m_limit;
    int bytes = 0;
    socklen_t sl = sizeof(bytes);
    if (getsockopt(c->sock, SOL_SOCKET, SO_RCVBUF, &bytes, &sl) != 0 ||
        bytes <= 0)
        return M_MIN;
    uint32_t per_pkt = (MAX_UDP_PAYLOAD - PKT_HDR_SIZE - SEG_SIZE) / record_size;
    if (per_pkt > MAX_RECORDS_PER_PACKET) per_pkt = MAX_RECORDS_PER_PACKET;
    uint64_t m = (uint64_t)bytes / SKB_TRUESIZE * per_pkt;
    return m > M_MAX ? M_MAX : (uint32_t)m;
}

static uint32_t grant_m(const rx_ctx *c, uint32_t proposed,
                        uint16_t record_size) {
    uint32_t limit = buffer_limit_m(c, record_size);
    uint32_t m = proposed < limit ? proposed : limit;
    if (m < M_MIN) m = M_MIN;
    if (m > M_MAX) m = M_MAX;
    return m;
}

/* Flush the write queue and close. Returns -1 if any write failed. */
static int rx_close_file(rx_ctx *c) {
    int rc = writer_stop(c->writer);
    c->writer = NULL;
    if (c->file_fd >= 0) {
        if (close(c->file_fd) != 0) rc = -1;
        c->file_fd = -1;
    }
    free(c->bitmap);
    c->bitmap = NULL;
    c->active = 0;
    c->nrecv = 0;
    return rc;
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

static void send_ack(rx_ctx *c) {
    pkt_hdr_t ack;
    memset(&ack, 0, sizeof(ack));
    ack.type        = PKT_FILE_HDR_ACK;
    ack.record_size = c->record_size;
    ack.file_size   = c->file_size;
    ack.param       = c->m_grant;
    hdr_swap(&ack);
    send_pkt(c, &ack, PKT_HDR_SIZE);
}

/* Handle FILE_HDR: create the output file and bitmap, then ACK. A
 * duplicate of the header for the transfer already in progress (lost
 * ACK, delayed copy) only re-ACKs and never touches the file. */
static int handle_file_hdr(rx_ctx *c, const uint8_t *buf, ssize_t len) {
    if (len < (ssize_t)(PKT_HDR_SIZE + 1)) return -1;
    pkt_hdr_t h;
    memcpy(&h, buf, PKT_HDR_SIZE);
    hdr_swap(&h);
    if (!valid_record_size(h.record_size)) {
        fprintf(stderr, "receiver: bad record_size %u\n", h.record_size);
        return -1;
    }
    /* filename must be NUL-terminated inside the datagram */
    if (!memchr(buf + PKT_HDR_SIZE, '\0', (size_t)len - PKT_HDR_SIZE)) {
        fprintf(stderr, "receiver: unterminated filename in FILE_HDR\n");
        return -1;
    }
    const char *name = safe_name((const char *)buf + PKT_HDR_SIZE);
    if (!name) {
        fprintf(stderr, "receiver: bad filename in FILE_HDR\n");
        return -1;
    }

    if (c->active && h.file_size == c->file_size &&
        h.record_size == c->record_size && h.param == c->m_req &&
        !strcmp(name, c->path)) {
        send_ack(c);                       /* duplicate: keep the data */
        return 0;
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
    c->m_req        = h.param;
    c->m_grant      = grant_m(c, h.param, h.record_size);
    c->io_error     = 0;
    c->total        = total_records(h.file_size, h.record_size);
    size_t bmp_bytes = ((size_t)c->total + 7) / 8;
    c->bitmap = bmp_bytes ? calloc(bmp_bytes, 1) : NULL;
    if (bmp_bytes && !c->bitmap) {
        fprintf(stderr, "receiver: bitmap alloc failed\n");
        rx_close_file(c);
        return -1;
    }
    /* one queue slot per segment: M slots can hold a whole blast */
    c->writer = writer_start(c->file_fd, c->m_grant);
    if (!c->writer) {
        fprintf(stderr, "receiver: cannot start disk writer\n");
        rx_close_file(c);
        return -1;
    }
    c->active = 1;
    fprintf(stderr, "receiver: FILE_HDR '%s' size=%u rec=%u M=%u "
                    "(proposed %u)\n", name, h.file_size, h.record_size,
            c->m_grant, h.param);
    send_ack(c);
    return 0;
}

/* Handle a DATA packet: pwrite() each segment at its record offset
 * and mark the records in the bitmap. */
static int handle_data(rx_ctx *c, const uint8_t *buf, ssize_t len) {
    if (!c->active) return 0;               /* no file open yet: ignore */
    pkt_hdr_t h;
    memcpy(&h, buf, PKT_HDR_SIZE);
    hdr_swap(&h);
    if (h.record_size != c->record_size || h.file_size != c->file_size)
        return 0;                           /* not part of this transfer */
    if (h.nseg == 0 || h.nseg > MAX_SEGMENTS) return 0;
    uint32_t off = pkt_body_off(&h);
    if ((uint64_t)off > (uint64_t)len) return 0;

    seg_t segs[MAX_SEGMENTS];
    for (int i = 0; i < h.nseg; i++) {
        memcpy(&segs[i], buf + PKT_HDR_SIZE + (size_t)i * SEG_SIZE, SEG_SIZE);
        seg_swap(&segs[i]);
    }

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
        if (wlen > 0 &&
            writer_push(c->writer, cur, wlen, (off_t)file_off) != 0) {
            c->io_error = 1;
            return -1;
        }
        for (uint32_t r = st; r <= en; r++) bitmap_set(c, r);
        cur += (size_t)nrec * h.record_size;
    }
    return 0;
}

/* Build and send REC_MISS for blast [q->blast_start, q->blast_end].
 * Reports up to MAX_REC_MISS_SEGMENTS missing ranges; if more remain, the next
 * IS_BLAST_OVER round reports the rest (the loop converges). */
static int send_rec_miss(rx_ctx *c, const pkt_hdr_t *q) {
    uint8_t buf[PKT_HDR_SIZE + MAX_REC_MISS_SEGMENTS * SEG_SIZE];
    pkt_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.type        = PKT_REC_MISS;
    h.record_size = c->record_size;
    h.file_size   = c->file_size;
    h.blast_start = q->blast_start;
    h.blast_end   = q->blast_end;
    h.param       = q->param;   /* echo query sequence number */

    uint8_t nseg = 0;

    if (c->active && c->total > 0) {
        uint32_t lo = q->blast_start, hi = q->blast_end;
        if (hi >= c->total) hi = c->total - 1;
        for (uint32_t r = lo; r <= hi && nseg < MAX_REC_MISS_SEGMENTS; r++) {
            if (bitmap_get(c, r)) continue;
            uint32_t run_end = r;
            while (run_end + 1 <= hi && !bitmap_get(c, run_end + 1))
                run_end++;
            seg_t sg = { r, run_end };
            seg_swap(&sg);
            memcpy(buf + PKT_HDR_SIZE + (size_t)nseg * SEG_SIZE, &sg, SEG_SIZE);
            nseg++;
            r = run_end;
        }
    }
    /* before confirming the last blast, make sure the data really got
     * written: an empty list tells the sender the transfer succeeded */
    if (nseg == 0 && c->active && c->total > 0 &&
        q->blast_end >= c->total - 1 && writer_drain(c->writer) != 0) {
        c->io_error = 1;
        return -1;
    }

    h.nseg = nseg;
    hdr_swap(&h);
    memcpy(buf, &h, PKT_HDR_SIZE);
    size_t len = PKT_HDR_SIZE + (size_t)nseg * SEG_SIZE;
    return send_pkt(c, buf, len);
}

/* Dispatch one received datagram. Returns 1 when a valid FIN for a
 * fully received file arrives. */
static int dispatch(rx_ctx *c, const uint8_t *buf, ssize_t len,
                    const struct sockaddr_in *src) {
    if (len < (ssize_t)PKT_HDR_SIZE) return 0;
    pkt_hdr_t h;
    memcpy(&h, buf, PKT_HDR_SIZE);
    hdr_swap(&h);

    if (h.type == PKT_FILE_HDR) {
        if (c->active && !same_peer(c, src)) return 0;   /* busy: ignore */
        struct sockaddr_in prev = c->peer;
        int had = c->have_peer;
        c->peer = *src;
        c->have_peer = 1;
        if (handle_file_hdr(c, buf, len) != 0 && !c->active) {
            c->peer = prev;                  /* rejected: forget sender */
            c->have_peer = had;
        }
        return 0;
    }
    if (!c->active || !same_peer(c, src)) return 0;      /* stranger */

    switch (h.type) {
    case PKT_DATA:
        if (handle_data(c, buf, len) != 0)
            fprintf(stderr, "receiver: DATA handling failed\n");
        break;
    case PKT_IS_BLAST_OVER:
        /* answered identically during Phase 2 and the FIN linger */
        send_rec_miss(c, &h);
        break;
    case PKT_FIN:
        if (c->nrecv >= c->total) return 1;
        fprintf(stderr, "receiver: ignoring FIN, only %u/%u records "
                        "received\n", c->nrecv, c->total);
        break;
    default:
        break;                               /* ACK / REC_MISS: not for us */
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <port> [linger_sec] [loss]\n", argv[0]);
        return 1;
    }
    long port_l = atol(argv[1]);
    if (port_l < 1 || port_l > 65535) {
        fprintf(stderr, "receiver: bad port %s\n", argv[1]);
        return 1;
    }
    uint16_t port = (uint16_t)port_l;
    int linger_sec = argc > 2 ? atoi(argv[2]) : DEFAULT_LINGER_SEC;
    if (linger_sec < 0) linger_sec = 0;
    double loss = argc > 3 ? atof(argv[3]) : -1.0;
    garbler_init(loss);
    const char *max_m = argc > 4 ? argv[4] : getenv("BLAST_MAX_M");

    rx_ctx c;
    memset(&c, 0, sizeof(c));
    c.sock = -1;
    c.file_fd = -1;
    c.m_limit = max_m ? (uint32_t)strtoul(max_m, NULL, 10) : 0;
    signal(SIGXFSZ, SIG_IGN);   /* report "file too large" as an error */

    c.sock = udp_socket();
    if (c.sock < 0 || udp_bind(c.sock, port) != 0) {
        fprintf(stderr, "receiver: cannot bind port %u: %s\n",
                port, strerror(errno));
        return 1;
    }
    fprintf(stderr, "receiver: listening on UDP port %u\n", port);

    double t0 = blast_now_sec();
    double last_rx = t0;
    uint8_t buf[RECV_CAP];
    int fin = 0, aborted = 0;
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);

    while (!fin) {
        ssize_t len = net_recv(c.sock, buf, sizeof(buf), POLL_MS, &src, &slen);
        if (len < 0 && errno != EINTR && errno != ECONNREFUSED) {
            fprintf(stderr, "receiver: recv error: %s\n", strerror(errno));
            aborted = 1;
            break;
        }
        if (len <= 0) {
            /* before any sender shows up we wait forever; once a transfer
             * is under way a silent sender is a dead sender */
            if (c.active && blast_now_sec() - last_rx > RX_IDLE_ABORT_SEC) {
                fprintf(stderr, "receiver: sender silent for %ds, aborting\n",
                        RX_IDLE_ABORT_SEC);
                aborted = 1;
                break;
            }
            continue;
        }
        if (c.active && same_peer(&c, &src)) last_rx = blast_now_sec();
        fin = dispatch(&c, buf, len, &src);
        if (c.io_error) { aborted = 1; break; }
    }

    /* ---------- Phase 3: linger, answering IS_BLAST_OVER retransmits -- */
    if (fin) {
        fprintf(stderr, "receiver: FIN received, lingering %ds\n", linger_sec);
        double deadline = blast_now_sec() + linger_sec;
        for (;;) {
            int rem = (int)((deadline - blast_now_sec()) * 1000.0);
            if (rem <= 0) break;
            ssize_t len = net_recv(c.sock, buf, sizeof(buf), rem, &src, &slen);
            if (len == 0) break;
            if (len < 0) {
                if (errno == EINTR || errno == ECONNREFUSED) continue;
                break;
            }
            dispatch(&c, buf, len, &src);    /* a repeated FIN is harmless */
        }
    }

    int complete = c.active && c.nrecv >= c.total;
    uint32_t got = c.nrecv;
    if (rx_close_file(&c) != 0 || c.io_error) {
        fprintf(stderr, "receiver: disk write failed\n");
        complete = 0;
    }
    if (!complete)
        fprintf(stderr, "receiver: transfer INCOMPLETE (%u/%u records)\n",
                got, c.total);
    close(c.sock);
    double elapsed = blast_now_sec() - t0;
    stats_report("receiver", elapsed, c.file_size);
    return (complete && !aborted) ? 0 : 1;
}
