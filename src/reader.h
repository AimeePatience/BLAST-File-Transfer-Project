/*
 * reader.h - sender-side transport buffer B' and disk-reader thread.
 *
 * A thread reads the file sequentially into a ring of `cap` records
 * while the network thread sends. Record r lives in slot r % cap. The
 * ring holds the unacknowledged blast (so retransmissions come from
 * memory) plus read-ahead for the next one.
 */
#ifndef BLAST_READER_H
#define BLAST_READER_H

#include <stdint.h>

typedef struct reader reader_t;

/* cap must be >= the blast size M. Returns NULL on failure. */
reader_t *reader_start(int fd, uint16_t record_size, uint32_t total,
                       uint32_t cap);

/* Nonzero if record rec can be taken without waiting for the disk. */
int reader_ready(reader_t *rd, uint32_t rec);

/* Wait for record rec and return a pointer to its record_size bytes,
 * valid until reader_release() moves past it. rec must lie in
 * [released, released + cap). Returns NULL on a read error. */
const uint8_t *reader_get(reader_t *rd, uint32_t rec);

/* All records below `base` are acknowledged; their slots may be reused. */
void reader_release(reader_t *rd, uint32_t base);

void reader_stop(reader_t *rd);

#endif /* BLAST_READER_H */
