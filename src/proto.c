#define _DEFAULT_SOURCE
#include "proto.h"

#include <endian.h>

int valid_record_size(uint16_t rs) {
    return rs == 256 || rs == 512 || rs == 1024;
}

uint32_t total_records(uint32_t file_size, uint16_t record_size) {
    if (file_size == 0 || record_size == 0) return 0;
    return (file_size + record_size - 1) / record_size;
}

void hdr_swap(pkt_hdr_t *h) {
    h->record_size = htole16(h->record_size);
    h->file_size   = htole32(h->file_size);
    h->blast_start = htole32(h->blast_start);
    h->blast_end   = htole32(h->blast_end);
    h->param       = htole32(h->param);
    h->flags       = htole16(h->flags);
    /* checksum is a raw byte-sum result handled by net.c */
}

void seg_swap(seg_t *s) {
    s->st  = htole32(s->st);
    s->end = htole32(s->end);
}

/* RFC 1071 one's-complement sum over bytes (byte-order independent as
 * long as both ends use the same function over the same byte stream). */
uint16_t blast_checksum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sum = 0;
    while (len > 1) { sum += (uint32_t)p[0] | ((uint32_t)p[1] << 8); p += 2; len -= 2; }
    if (len) sum += p[0];
    while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
    return (uint16_t)~sum;
}
