/*
 * proto.h - BLAST protocol shared definitions.
 *
 * Wire format (all integers little-endian, packed; converted explicitly
 * so the code is correct on any host byte order):
 *   pkt_hdr_t header (24 bytes)
 *   seg_t[nseg]     segment list (8 bytes each)
 *   payload         DATA packets only: nrec * record_size bytes
 *
 * Every packet carries a 16-bit Internet checksum in the header
 * (`checksum` field, computed over the whole datagram with that field
 * zeroed). net_send() fills it in and net_recv() silently discards
 * datagrams that fail verification, so corruption behaves like loss.
 *
 * FILE_HDR carries the filename as a NUL-terminated string right after
 * the header (nseg = 0).
 */
#ifndef BLAST_PROTO_H
#define BLAST_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* ---- tunables ---- */
#define REC_SIZE_MIN            256
#define REC_SIZE_MAX            1024
#define MAX_RECORDS_PER_PACKET  16    /* spec: max 16 records per packet */
#define MAX_SEGMENTS            16    /* spec: packet may hold N>=1 segments */
#define MAX_REC_MISS_SEGMENTS   128   /* REC_MISS is a small control packet,
                                         so it can report more ranges per
                                         round than a DATA packet */
#define MAX_FILENAME            128
#define M_MIN                   200   /* spec range for M */
#define M_MAX                   10000
#define MAX_UDP_PAYLOAD         1400  /* cap whole UDP payload ~MTU-safe */
#define FILE_HDR_TIMEOUT_MS     1000
#define BLAST_OVER_TIMEOUT_MS   50    /* first IS_BLAST_OVER timeout ... */
#define BLAST_OVER_TIMEOUT_MAX  400   /* ... doubled per miss up to this */
#define MAX_RETRIES             10    /* FILE_HDR attempts */
#define MAX_QUERY_RETRIES       20    /* consecutive IS_BLAST_OVER timeouts */
#define FIN_REPEATS             5
#define FIN_GAP_MS              20
#define DEFAULT_M               2000  /* records per blast, range 200-10000 */
#define DEFAULT_RECORD_SIZE     512
#define DEFAULT_LINGER_SEC      5
#define RX_IDLE_ABORT_SEC       30    /* receiver gives up if sender vanishes */

/* ---- packet types ---- */
enum pkt_type {
    PKT_FILE_HDR       = 1,
    PKT_FILE_HDR_ACK   = 2,
    PKT_DATA           = 3,
    PKT_IS_BLAST_OVER  = 4,
    PKT_REC_MISS       = 5,
    PKT_FIN            = 6
};

#pragma pack(push, 1)
typedef struct {
    uint8_t  type;           /* enum pkt_type */
    uint8_t  nseg;           /* number of segment entries following header */
    uint16_t record_size;    /* bytes per record (256/512/1024) */
    uint32_t file_size;      /* total file size in bytes */
    uint32_t blast_start;    /* first record index of blast (inclusive) */
    uint32_t blast_end;      /* last record index of blast (inclusive) */
    uint32_t param;          /* FILE_HDR: M proposed by sender;
                                FILE_HDR_ACK: M granted by receiver;
                                query sequence number
                                for IS_BLAST_OVER / REC_MISS */
    uint16_t flags;          /* unused, must be 0 */
    uint16_t checksum;       /* Internet checksum of the datagram */
} pkt_hdr_t;                 /* 24 bytes */

typedef struct {
    uint32_t st;             /* first record of segment (inclusive) */
    uint32_t end;            /* last record of segment (inclusive) */
} seg_t;                     /* 8 bytes */
#pragma pack(pop)

#define PKT_HDR_SIZE   ((uint32_t)sizeof(pkt_hdr_t))
#define SEG_SIZE       ((uint32_t)sizeof(seg_t))
#define CHECKSUM_OFF   22u   /* offsetof(pkt_hdr_t, checksum) */

/* Host <-> wire (little-endian) conversion. The operation is its own
 * inverse, so the same function is used in both directions. They work on
 * a header/segment *copy*; never call them on a packed buffer in place
 * unless you mean to. */
void hdr_swap(pkt_hdr_t *h);
void seg_swap(seg_t *s);

/* Internet (RFC 1071) checksum helpers used by net.c. */
uint16_t blast_checksum(const void *buf, size_t len);

/* offset of payload / type-specific body inside a received packet */
static inline uint32_t pkt_body_off(const pkt_hdr_t *h) {
    return PKT_HDR_SIZE + (uint32_t)h->nseg * SEG_SIZE;
}

int      valid_record_size(uint16_t rs);
uint32_t total_records(uint32_t file_size, uint16_t record_size);

#endif /* BLAST_PROTO_H */
