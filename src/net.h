/*
 * net.h - minimal UDP helper layer shared by sender and receiver.
 * All application traffic goes through net_send()/net_recv() so the
 * garbler (Person C) can drop packets on both sides.
 */
#ifndef BLAST_NET_H
#define BLAST_NET_H

#include <netinet/in.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

int udp_socket(void);
int udp_bind(int fd, uint16_t port);
int udp_connect_host(int fd, const char *host, uint16_t port);

/* Sends len bytes. If dst is non-NULL the datagram is sent to that
 * address (sendto), otherwise the socket must be connect()ed.
 * Returns len on success (including simulated drops), -1 on error. */
ssize_t net_send(int fd, const void *buf, size_t len,
                 const struct sockaddr_in *dst);

/* Receives one datagram with a poll() timeout. If src is non-NULL the
 * sender's address is stored there (and *slen set).
 * Returns payload length, 0 on timeout, -1 on error. */
ssize_t net_recv(int fd, void *buf, size_t cap, int timeout_ms,
                 struct sockaddr_in *src, socklen_t *slen);

#endif /* BLAST_NET_H */
