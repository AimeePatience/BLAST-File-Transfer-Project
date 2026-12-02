#define _GNU_SOURCE
#include "net.h"
#include "garbler.h"
#include "stats.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <string.h>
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

ssize_t net_send(int fd, const void *buf, size_t len,
                 const struct sockaddr_in *dst) {
    if (garbler_should_drop())
        return (ssize_t)len;              /* simulated loss: pretend sent */
    ssize_t r;
    if (dst)
        r = sendto(fd, buf, len, 0, (const struct sockaddr *)dst,
                   sizeof(*dst));
    else
        r = send(fd, buf, len, 0);
    if (r > 0) g_stats.pkts_sent++;
    return r;
}

ssize_t net_recv(int fd, void *buf, size_t cap, int timeout_ms,
                 struct sockaddr_in *src, socklen_t *slen) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr == 0) return 0;                /* timeout */
    if (pr < 0)  return -1;
    socklen_t sl = src ? sizeof(*src) : 0;
    ssize_t r = recvfrom(fd, buf, cap, 0,
                         src ? (struct sockaddr *)src : NULL,
                         src ? &sl : NULL);
    if (src) *slen = sl;
    if (r > 0) g_stats.pkts_recv++;
    return r;
}
