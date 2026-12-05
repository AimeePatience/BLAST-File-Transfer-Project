#define _GNU_SOURCE
#include "reader.h"
#include "diskdelay.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define READ_CHUNK 16u   /* records per pread() */

struct reader {
    int             fd;
    uint16_t        rs;
    uint32_t        total, cap;
    uint8_t        *ring;
    uint32_t        filled;   /* records [0, filled) have been read */
    uint32_t        base;     /* records [0, base) are acknowledged */
    int             stop, error;
    long            delay_us;
    pthread_t       thread;
    pthread_mutex_t lock;
    pthread_cond_t  can_fill, has_data;
};

/* pread() exactly len bytes, zero-padding past end of file. */
static int read_full(int fd, uint8_t *out, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, out + done, len - done, off + (off_t)done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (n == 0) break;
        done += (size_t)n;
    }
    memset(out + done, 0, len - done);
    return 0;
}

static void *reader_main(void *arg) {
    reader_t *rd = arg;
    pthread_mutex_lock(&rd->lock);
    while (!rd->stop && rd->filled < rd->total) {
        uint32_t used = rd->filled - rd->base;
        if (used >= rd->cap) {                      /* buffer full */
            pthread_cond_wait(&rd->can_fill, &rd->lock);
            continue;
        }
        uint32_t first = rd->filled, slot = first % rd->cap;
        uint32_t n = rd->cap - used;                /* free slots */
        if (n > rd->cap - slot)    n = rd->cap - slot;     /* no wrap */
        if (n > rd->total - first) n = rd->total - first;
        if (n > READ_CHUNK)        n = READ_CHUNK;
        if (rd->delay_us)          n = 1;           /* record at a time */
        pthread_mutex_unlock(&rd->lock);

        /* disk I/O happens without the lock: the network thread never
         * touches slots at or beyond `filled` */
        disk_delay(rd->delay_us);
        int rc = read_full(rd->fd, rd->ring + (size_t)slot * rd->rs,
                           (size_t)n * rd->rs, (off_t)first * rd->rs);
        if (rc != 0)
            fprintf(stderr, "sender: pread failed: %s\n", strerror(errno));

        pthread_mutex_lock(&rd->lock);
        if (rc != 0) { rd->error = 1; break; }
        rd->filled = first + n;
        pthread_cond_signal(&rd->has_data);
    }
    pthread_cond_signal(&rd->has_data);
    pthread_mutex_unlock(&rd->lock);
    return NULL;
}

reader_t *reader_start(int fd, uint16_t record_size, uint32_t total,
                       uint32_t cap) {
    reader_t *rd = calloc(1, sizeof(*rd));
    if (!rd) return NULL;
    rd->fd = fd;
    rd->rs = record_size;
    rd->total = total;
    rd->cap = cap;
    rd->delay_us = disk_delay_us();
    rd->ring = malloc((size_t)cap * record_size);
    pthread_mutex_init(&rd->lock, NULL);
    pthread_cond_init(&rd->can_fill, NULL);
    pthread_cond_init(&rd->has_data, NULL);
    if (!rd->ring || pthread_create(&rd->thread, NULL, reader_main, rd) != 0) {
        free(rd->ring);
        free(rd);
        return NULL;
    }
    return rd;
}

int reader_ready(reader_t *rd, uint32_t rec) {
    pthread_mutex_lock(&rd->lock);
    int ready = rec < rd->filled;
    pthread_mutex_unlock(&rd->lock);
    return ready;
}

const uint8_t *reader_get(reader_t *rd, uint32_t rec) {
    pthread_mutex_lock(&rd->lock);
    while (rec >= rd->filled && !rd->error)
        pthread_cond_wait(&rd->has_data, &rd->lock);
    int ok = rec < rd->filled;
    pthread_mutex_unlock(&rd->lock);
    return ok ? rd->ring + (size_t)(rec % rd->cap) * rd->rs : NULL;
}

void reader_release(reader_t *rd, uint32_t base) {
    pthread_mutex_lock(&rd->lock);
    rd->base = base;
    pthread_cond_signal(&rd->can_fill);
    pthread_mutex_unlock(&rd->lock);
}

void reader_stop(reader_t *rd) {
    if (!rd) return;
    pthread_mutex_lock(&rd->lock);
    rd->stop = 1;
    pthread_cond_signal(&rd->can_fill);
    pthread_mutex_unlock(&rd->lock);
    pthread_join(rd->thread, NULL);
    pthread_mutex_destroy(&rd->lock);
    pthread_cond_destroy(&rd->can_fill);
    pthread_cond_destroy(&rd->has_data);
    free(rd->ring);
    free(rd);
}
