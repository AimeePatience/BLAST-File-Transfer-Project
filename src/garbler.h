/*
 * garbler.h - controlled packet-loss / corruption injector.
 *
 * Loss probability comes from the BLAST_LOSS environment variable
 * (0.0 .. 1.0) or an explicit garbler_init(p) argument. Every UDP
 * payload that passes through net_send() is dropped with that
 * probability, on both the data and control paths.
 *
 * BLAST_CORRUPT (0.0 .. 1.0) additionally flips one random bit in that
 * fraction of the datagrams that are actually sent; the protocol
 * checksum must catch them.
 */
#ifndef BLAST_GARBLER_H
#define BLAST_GARBLER_H

#include <stddef.h>

void garbler_init(double loss);   /* loss < 0 -> read BLAST_LOSS env */
int  garbler_should_drop(void);   /* nonzero => drop this payload */
void garbler_maybe_corrupt(void *buf, size_t len);

#endif /* BLAST_GARBLER_H */
