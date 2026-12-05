/*
 * writer.h - receiver-side transport buffer B' and disk-writer thread.
 *
 * The network thread queues each received segment; a thread pwrite()s
 * them. The queue is bounded: when the disk falls behind, writer_push()
 * blocks, and any datagrams the kernel then drops are recovered by the
 * normal REC_MISS loop.
 */
#ifndef BLAST_WRITER_H
#define BLAST_WRITER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define WRITER_SLOT_SIZE 1536   /* >= largest datagram accepted */

typedef struct writer writer_t;

writer_t *writer_start(int fd, uint32_t nslots);

/* Copy len (<= WRITER_SLOT_SIZE) bytes into the queue, to be written at
 * file offset off. Returns -1 if a previous write failed. */
int writer_push(writer_t *w, const void *data, size_t len, off_t off);

/* Wait until everything queued is written. -1 if any write failed. */
int writer_drain(writer_t *w);

/* Drain, stop the thread and free. -1 if any write failed. */
int writer_stop(writer_t *w);

#endif /* BLAST_WRITER_H */
