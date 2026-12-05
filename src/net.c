#define _GNU_SOURCE
#include "net.h"
#include "garbler.h"
#include "stats.h"
#include "proto.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <unistd.h>

int udp_socket(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    /* BLAST fires whole blasts at the wire; give the kernel socket
     * buffers room so bursts are not dropped before recvfrom(). */
    int bufsize = 4 * 1024 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    return fd;
}

int udp_bind(int fd, uint16_t port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    return bind(fd, (struct sockaddr *)&a, sizeof(a));
}

int udp_connect_host(int fd, const char *host, uint16_t port) {
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char ps[16];
    snprintf(ps, sizeof(ps), "%u", (unsigned)port);
    if (getaddrinfo(host, ps, &hints, &res) != 0) return -1;
    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    return rc;
}

#define NET_MAX_DGRAM 2048

ssize_t net_send(int fd, const void *buf, size_t len,
                 const struct sockaddr_in *dst) {
    if (len < PKT_HDR_SIZE || len > NET_MAX_DGRAM) { errno = EMSGSIZE; return -1; }
    if (garbler_should_drop())
        return (ssize_t)len;              /* simulated loss: pretend sent */

    /* stamp the checksum on a private copy (callers pass const data) */
    uint8_t out[NET_MAX_DGRAM];
    memcpy(out, buf, len);
    out[CHECKSUM_OFF] = out[CHECKSUM_OFF + 1] = 0;
    uint16_t ck = blast_checksum(out, len);
    out[CHECKSUM_OFF]     = (uint8_t)(ck & 0xff);
    out[CHECKSUM_OFF + 1] = (uint8_t)(ck >> 8);
    garbler_maybe_corrupt(out, len);      /* flips a bit after checksumming */

    ssize_t r;
    if (dst)
        r = sendto(fd, out, len, 0, (const struct sockaddr *)dst,
                   sizeof(*dst));
    else
        r = send(fd, out, len, 0);
    if (r > 0) { g_stats.pkts_sent++; g_stats.data_bytes += (uint64_t)r; }
    return r;
}

ssize_t net_recv(int fd, void *buf, size_t cap, int timeout_ms,
                 struct sockaddr_in *src, socklen_t *slen) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    for (;;) {
        pfd.revents = 0;
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr == 0) return 0;            /* timeout */
        if (pr < 0)  return -1;
        socklen_t sl = src ? sizeof(*src) : 0;
        ssize_t r = recvfrom(fd, buf, cap, 0,
                             src ? (struct sockaddr *)src : NULL,
                             src ? &sl : NULL);
        if (src && slen) *slen = sl;
        if (r < 0) return -1;
        if (r >= (ssize_t)PKT_HDR_SIZE && (size_t)r <= NET_MAX_DGRAM) {
            uint8_t tmp[NET_MAX_DGRAM];
            memcpy(tmp, buf, (size_t)r);
            uint16_t got = (uint16_t)(tmp[CHECKSUM_OFF] |
                                      (tmp[CHECKSUM_OFF + 1] << 8));
            tmp[CHECKSUM_OFF] = tmp[CHECKSUM_OFF + 1] = 0;
            if (blast_checksum(tmp, (size_t)r) == got) {
                g_stats.pkts_recv++;
                return r;
            }
        }
        g_stats.pkts_bad++;               /* corrupt/runt: treat as lost */
        if (timeout_ms > 0) {             /* keep the remaining budget */
            struct timespec t1;
            clock_gettime(CLOCK_MONOTONIC, &t1);
            long el = (t1.tv_sec - t0.tv_sec) * 1000L +
                      (t1.tv_nsec - t0.tv_nsec) / 1000000L;
            timeout_ms -= (int)el;
            if (timeout_ms <= 0) return 0;
        }
    }
}
