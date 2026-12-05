#define _GNU_SOURCE
#include "writer.h"
#include "diskdelay.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    off_t   off;
    size_t  len;
    uint8_t data[WRITER_SLOT_SIZE];
} slot_t;

struct writer {
    int             fd;
    uint32_t        nslots;
    slot_t         *slots;
    uint32_t        head;     /* next slot to write to disk */
    uint32_t        count;    /* queued slots, including the one in flight */
    int             stop, error;
    long            delay_us;
    pthread_t       thread;
    pthread_mutex_t lock;
    pthread_cond_t  not_empty, not_full, empty;
};

static int write_full(int fd, const uint8_t *p, size_t len, off_t off) {
    while (len > 0) {
        ssize_t n = pwrite(fd, p, len, off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n; len -= (size_t)n; off += n;
    }
    return 0;
}

static void *writer_main(void *arg) {
    writer_t *w = arg;
    pthread_mutex_lock(&w->lock);
    for (;;) {
        while (w->count == 0 && !w->stop)
            pthread_cond_wait(&w->not_empty, &w->lock);
        if (w->count == 0) break;                   /* stopped and drained */
        slot_t *s = &w->slots[w->head];
        int skip = w->error;
        pthread_mutex_unlock(&w->lock);

        /* the slot stays counted, so the producer cannot overwrite it */
        int rc = 0;
        if (!skip) {
            disk_delay(w->delay_us);
            rc = write_full(w->fd, s->data, s->len, s->off);
            if (rc != 0)
                fprintf(stderr, "receiver: pwrite failed: %s\n",
                        strerror(errno));
        }

        pthread_mutex_lock(&w->lock);
        if (rc != 0) w->error = 1;
        w->head = (w->head + 1) % w->nslots;
        w->count--;
        pthread_cond_signal(&w->not_full);
        if (w->count == 0) pthread_cond_signal(&w->empty);
    }
    pthread_mutex_unlock(&w->lock);
    return NULL;
}

writer_t *writer_start(int fd, uint32_t nslots) {
    writer_t *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->fd = fd;
    w->nslots = nslots;
    w->delay_us = disk_delay_us();
    w->slots = malloc((size_t)nslots * sizeof(slot_t));
    pthread_mutex_init(&w->lock, NULL);
    pthread_cond_init(&w->not_empty, NULL);
    pthread_cond_init(&w->not_full, NULL);
    pthread_cond_init(&w->empty, NULL);
    if (!w->slots || pthread_create(&w->thread, NULL, writer_main, w) != 0) {
        free(w->slots);
        free(w);
        return NULL;
    }
    return w;
}

int writer_push(writer_t *w, const void *data, size_t len, off_t off) {
    if (len > WRITER_SLOT_SIZE) return -1;
    pthread_mutex_lock(&w->lock);
    while (w->count == w->nslots && !w->error)
        pthread_cond_wait(&w->not_full, &w->lock);
    int failed = w->error;
    if (!failed) {
        slot_t *s = &w->slots[(w->head + w->count) % w->nslots];
        s->off = off;
        s->len = len;
        memcpy(s->data, data, len);
        w->count++;
        pthread_cond_signal(&w->not_empty);
    }
    pthread_mutex_unlock(&w->lock);
    return failed ? -1 : 0;
}

int writer_drain(writer_t *w) {
    pthread_mutex_lock(&w->lock);
    while (w->count > 0)
        pthread_cond_wait(&w->empty, &w->lock);
    int failed = w->error;
    pthread_mutex_unlock(&w->lock);
    return failed ? -1 : 0;
}

int writer_stop(writer_t *w) {
    if (!w) return 0;
    pthread_mutex_lock(&w->lock);
    w->stop = 1;
    pthread_cond_signal(&w->not_empty);
    pthread_mutex_unlock(&w->lock);
    pthread_join(w->thread, NULL);
    int failed = w->error;
    pthread_mutex_destroy(&w->lock);
    pthread_cond_destroy(&w->not_empty);
    pthread_cond_destroy(&w->not_full);
    pthread_cond_destroy(&w->empty);
    free(w->slots);
    free(w);
    return failed ? -1 : 0;
}
