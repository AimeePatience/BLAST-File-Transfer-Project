# BLAST Project Report — CSc412 Computer Networks

## 1. Introduction

BLAST transfers large files over UDP datagrams with minimal
acknowledgement overhead, in contrast to TCP's conservative
retransmission/ACK policy. The protocol has three phases:
connection setup (`FILE_HDR`/`FILE_HDR_ACK`), blast transfer with
`IS_BLAST_OVER`/`REC_MISS` recovery, and disconnect (`FIN` + receiver
linger). We implemented the full system in C over UDP/IPv4 sockets and
measured throughput under controlled packet loss injected by a garbler
module.

## 2. Design

- **Wire format** (`proto.h`): packed 24-byte header
  `{type, nseg, record_size, file_size, blast_start, blast_end, param}`
  followed by `nseg` segment records `{st_rec, end_rec}` and, for DATA
  packets, `nrec * record_size` bytes of record payload. The `param`
  field negotiates M during setup and carries a per-blast query
  sequence number during recovery.
- **Packet packing** (sender): up to 16 records per packet, up to 16
  segments per packet, whole datagram capped at 1400 bytes. Consecutive
  records merge into one segment; non-contiguous ranges (retransmits)
  form additional segments. Socket buffers are raised to 4 MB so blast
  bursts are not dropped by the kernel before `recvfrom()`.
- **Receiver**: writes each segment with a single `pwrite()` at
  `st_rec * record_size` and keeps a 1-bit-per-record received bitmap.
  `IS_BLAST_OVER(Mst,Mfin)` is answered by scanning the bitmap and
  grouping missing records into ranges — up to 128 ranges per
  `REC_MISS`, so even badly-damaged blasts usually resolve in one or
  two query rounds. `REC_MISS` echoes the query sequence number so the
  sender ignores stale answers from earlier rounds.
- **Loss recovery**: `FILE_HDR` (1 s) and `IS_BLAST_OVER` (200 ms)
  retransmission timers; DATA loss is detected implicitly by the
  blast-end query — only missing record ranges are resent. The
  garbler drops UDP payloads with probability p on both peers,
  covering data and control packets.
- **Async I/O**: sender reads records with `pread()` while packing;
  receiver writes with `pwrite()` on arrival — disk and network
  proceed asynchronously, and packets carry variable record counts
  because of it.
- **Robustness details**: everything is keyed by record number, never
  arrival order, so duplicates and reordering are harmless; the
  receiver re-ACKs duplicate `FILE_HDR`s; filenames are reduced to
  their basename before opening; the receiver lingers after `FIN` to
  answer retransmitted `IS_BLAST_OVER` queries.

## 3. Experimental setup

- Sender and receiver as separate processes on localhost (WSL2 Ubuntu,
  loopback UDP/IPv4); the same binaries run on two lab machines.
- Test file: 12 MB of `/dev/urandom` data; record size 512 B; M = 2000
  records/blast; loss rates 0%, 1%, 2%, 5%, 10%, 20%, 30%, two runs
  each (14 transfers total).
- Loss injection: `BLAST_LOSS=p` environment variable; every UDP
  payload is dropped independently with probability p on both peers.
- Correctness: `sha256sum` of the sent vs. received file after every
  run; edge cases (odd file size, record sizes 256/512/1024,
  M = 200–10000) verified separately.

## 4. Results

![BLAST throughput vs. packet loss rate](results/throughput_vs_loss.png)

Mean over 2 runs per loss rate (raw data in `results.csv`, per-loss
means in `results_avg.csv`):

| loss % | mean MB/s | mean sent pkts | mean dropped | mean retransmits | sha256 |
|--------|-----------|----------------|--------------|------------------|--------|
| 0      | 6.03      | 15083          | 0            | 6.5              | ok     |
| 1      | 13.73*    | 13597          | 132          | 1.5              | ok     |
| 2      | 7.42      | 13638          | 285          | 5.0              | ok     |
| 5      | 7.18      | 13471          | 678          | 5.5              | ok     |
| 10     | 3.99      | 13492          | 1492         | 12.5             | ok     |
| 20     | 1.35      | 13177          | 3341         | 37.5             | ok     |
| 30     | 0.46      | 13256          | 5692         | 112.0            | ok     |

\* the 1% mean is inflated by one fast run (18.2 MB/s); loopback
timing noise dominates at low loss rates.

Observations:

- Throughput is roughly flat (~6–7 MB/s) up to ~5% loss, then
  degrades sharply: ~4 MB/s at 10%, ~1.3 MB/s at 20%, ~0.46 MB/s at
  30%.
- The dominant cost at high loss is the blast-end recovery loop:
  every lost `IS_BLAST_OVER` or `REC_MISS` costs one 200 ms timeout,
  and at 30% loss there were ~112 retransmits — i.e. ~22 s of the
  ~26 s mean elapsed time is spent waiting for queries, not
  transferring data.
- Retransmission count grows roughly linearly with the injected loss
  rate, and the garbler's drop count confirms the loss rates were
  applied as configured.
- All 14 transfers produced byte-identical files (sha256 verified),
  including runs at 30% loss and an odd-sized file whose length is not
  a multiple of the record size — the protocol's record-number-keyed
  recovery works as specified.

## 5. Team roles

- **A — Sender** (`sender.c`): connection setup with FILE_HDR
  retransmission, blast construction with variable-size segments,
  IS_BLAST_OVER/REC_MISS recovery loop with query sequencing, FIN
  disconnect.
- **B — Receiver** (`receiver.c`): FILE_HDR handling and output-file
  creation, bitmap-based reception tracking, asynchronous `pwrite()`
  to disk, REC_MISS generation (up to 128 ranges), post-FIN linger.
- **C — Garbler/tests/report** (`garbler.c`, `stats.c`,
  `run_tests.sh`, `plot.py`, `plot.py`): loss-injection wrapper on
  `net_send()`, statistics collection, automated loss-rate sweep
  producing `results.csv`/`results_avg.csv`, throughput-vs-loss graph
  (`throughput_vs_loss.png`), and this report.
